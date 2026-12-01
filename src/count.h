/*
 * This file is a part of the ESPShell Arduino library (Espressif's ESP32-family CPUs)
 *
 * Latest source code can be found at Github: https://github.com/vvb333007/espshell/
 * Stable releases: https://github.com/vvb333007/espshell/tags
 *
 * Feel free to use this code as you wish: it is absolutely free for commercial and
 * non-commercial, education purposes.  Credits, however, would be greatly appreciated.
 *
 * Author: Viachesav Loglunov <vvb333007@gmail.com>
 */


 // -- Pulse Counter / Frequency Meter (PCNT) --
 //
 // ESP32 has 8 pulse counter units (ESP32S3 has 4) each of which is equipped
 // with 2 channels: channel#0 (is what espshell uses) and channel#1 (unused).
 //
 // This code uses the new PCNT driver (driver/pulse_cnt.h, ESP-IDF 5.x+). The new driver allocates
 // hardware units by itself: we can not ask for a specific unit number. Units used by the sketch
 // (if the sketch uses the same new driver) are never touched by ESPShell, the driver takes care of it.
 // NOTE: legacy driver (driver/pcnt.h) and the new one can not coexist in one firmware: IDF aborts at startup.
 //
 // Counters are described by /units[]/ array ("slots"). Slot number is NOT a hardware PCNT unit number anymore,
 // it is just an index which is used by ESPShell to reference a counter.
 //
 // /pcnt_unit/ convar: slots are searched in range [pcnt_unit .. COUNT_UNITS_MAX). Increasing /pcnt_unit/ decreases
 // the maximum number of counters ESPShell can run simultaneously, thus leaving some hardware units free for the sketch.
 //
 // There are different types of counting:
 //
 // 1. Immediate counting: command "count PIN_NUMBER", a blocking call. User waits for the command to complete
 // 2. Background counting: command "count ... &", user can issue new espshell commands immediately
 // 3. Triggered counting (either immediate or background: "count ... trigger" or  "count ... trigger &"
 //
 // Terminology:
 // "measurement time", "wait" or "delay" - is the time interval when counter is counting (not paused). Accuracy of this one defines overall measurement accuracy
 // "trigger", "trigger state" - a counter, which is paused and gets resumed by the first incoming pulse; a counter waiting to be resumed
 // "pcnt overflow interrupt" - a callback (called from the PCNT driver ISR) which gets called each time counter reaches 20000 pulses
 // "GPIO anyedge interrupt" - an ISR which gets called on incoming pulse
 //
 // TODO: "trigger" counter must record a timestamp & enable counting inside the ISR.
 // TODO: Current implementation has a delay of tens
 // TODO: of microseconds before 1st pulse and actual counting since the code uses task notifications
 // TODO: (pcnt_unit_start() is ISR-safe when CONFIG_PCNT_CTRL_FUNC_IN_IRAM is set)
 // TODO: Make /pcnt_counters/ _Atomic. Use atomic_load/atomic_store/atomic_fetch_add/sub
 // TODO: make lockless access to the units[] array: use _Atomic /.in_use/ for that
 // TODO: to get rid of all these mutexes
 // TODO: Make <1Hz display possible
 //
#if COMPILING_ESPSHELL

#define TRIGGER_POLL    1000           // A keypress check interval, msec (better keep it >= PULSE_WAIT)
#define PULSE_WAIT      1000           // Default measurement time, msec
#define PCNT_OVERFLOW   20000          // PCNT interrupt every 20000 pulses (range is [1..32767])
#define COUNT_INFINITE  (uint64_t)(-1)

// Total number of PCNT units on this chip: 8 on ESP32, 4 on all others (S2, S3, C5, C6, H2, P4)
// SOC_PCNT_* macros are not a public API and may be absent/renamed depending on IDF version,
// so fall back to the target name. The value is only the size of units[] (number of slots):
// if there are less hardware units than slots, pcnt_new_unit() simply returns ESP_ERR_NOT_FOUND
#if defined(SOC_PCNT_GROUPS) && defined(SOC_PCNT_UNITS_PER_GROUP)
#  define COUNT_UNITS_MAX ((int)(SOC_PCNT_GROUPS * SOC_PCNT_UNITS_PER_GROUP))
#elif defined(CONFIG_IDF_TARGET_ESP32)
#  define COUNT_UNITS_MAX 8
#else
#  define COUNT_UNITS_MAX 4
#endif

static int               pcnt_unit = 0;                  // First slot which is allowed to use by ESPShell, convar (accessible thru "var" command)
static int               pcnt_counters = 0;              // Number of currently running counters.

static mutex_t PCNT_mux; // protects access to units[] array

// Counters are described by /units/ array, whose elements are per-counter data.
// Active (running) counters have their /units[].in_use/ field set to 1 and frequency information is approximate
// When counter stops, its information is filled in its units[] entry: exact number of pulses received, pin number, measurement
// interval and so on. Hardware unit is released when counter stops: /unit_handle/ and /channel_handle/ are set to NULL
//
// Through the code every counter is referenced simply by its number (index to units[]).
//
static volatile struct {
  unsigned int overflow;    // incremented in an ISR (counter overflow event, fires every 20000 pulses)
  unsigned int count;       // Pulses counted                         (only valid for stopped counters)
  uint64_t     interval;    // Measurement interval in microseconds   (precise value for stopped counters, approximate for running ones)

  unsigned int pin:8;            // Pin where pulses were counted

  unsigned int in_use:1;         // non-zero means slot is used by ESPShell
  unsigned int trigger:1;        // non-zero means counter is waiting for the first pulse to start counting. this flag is set to 0 by incoming pulse!
  unsigned int been_used:1;      // Set to 1 on a first use, never set to 0 afterwards
  unsigned int been_triggered:1; // is "trigger" counter been triggered by a pulse or was interrupted by user?
  unsigned int filter_enabled:1; // PCNT filter enabled?

  unsigned int filter_value:16;  // PCNT filter value, nanoseconds;
  unsigned int reserved3:3;

  uint64_t tsta;           // q_micros() just before counting starts
  task_t   taskid;         // ID of the task responsible for counting

  pcnt_unit_handle_t    unit_handle;     // Hardware PCNT unit (driver handle), NULL if no hardware is attached to this slot
  pcnt_channel_handle_t channel_handle;  // Channel#0 of that unit

} units[COUNT_UNITS_MAX] = { 0 };


// Argument of count_pin_anyedge_interrupt(). When interrupt fires, the abovementioned function uses this argument
// to send an event to a calling task.
struct trigger_arg {
  task_t taskid;  // counter's task id
  unsigned int pin;     // pin that has generated the interrupt
};



// PCNT overflow callback. Called from the PCNT driver's ISR when counting limit is reached (20000 pulses, PCNT_OVERFLOW).
// Hardware resets the counter to 0 by itself. Interrupt status is cleared by the driver.
// Accesses units[] array without using mutex because this increment won't disrupt any data nor generate illegal memoy access
//
// /arg/ is the slot number (index to units[])
// Returns /false/: no higher priority task was woken by this callback
//
static bool IRAM_ATTR count_overflow_callback(UNUSED pcnt_unit_handle_t handle, UNUSED const pcnt_watch_event_data_t *event, void *arg) {
  const int unit = (int)(uintptr_t)arg;
  units[unit].overflow++;
  return false;
}


// ESPShell uses GPIO interrupt to catch the first pulse when counter is in "trigger" mode
// Once pulse is detected the interrupt is fired (count_pin_anyedge_interrupt(void *)) which disables further interrupts
// and unblocks counter task so counter can start counting. All these transient processes **may** have impact on accuracy
// at higher frequencies.
//

// "ISR Services" style interrupt handler.
// Called by the IDF whenever a pulse (edge) is detected on a pin
//
static void IRAM_ATTR count_pin_anyedge_interrupt(void *arg) {

  struct trigger_arg *t = (struct trigger_arg *)arg;

  // Send an event to PCNT task blocking on TaskNotifyWait so it can unblock and start counting.
  task_signal_from_isr(t->taskid, SIGNAL_GPIO);
  // Disable further interrupts immediately
  gpio_intr_disable(t->pin);
}



// Find first unused entry in units[] array.
// Entries are searched from /pcnt_unit/ to the end. Entries below /pcnt_unit/ are ignored: this limits number
// of PCNT units ESPShell can take simultaneously.
//
// The function also increments global active counters count (/pcnt_counters/)
// Only a slot is claimed here, hardware is allocated later by count_claim_hardware()
//
static int count_claim_unit() {
  int i;

  mutex_lock(PCNT_mux);
  for (i = (pcnt_unit < 0 ? 0 : pcnt_unit); i < COUNT_UNITS_MAX; i++) {
    if (!units[i].in_use) {

      // found one. mark it as /used/ and clear its counters
      units[i].in_use = 1;
      units[i].been_used = 1; // Only set to 1, never cleared.
      units[i].count = 0;
      units[i].overflow = 0;
      units[i].interval = 0;
      units[i].pin = 0;
      units[i].tsta = 0;
      units[i].trigger = 0;
      units[i].been_triggered = 0;
      units[i].filter_enabled = 0;
      units[i].filter_value = 0;
      units[i].unit_handle = NULL;
      units[i].channel_handle = NULL;
      units[i].taskid = taskid_self();
      pcnt_counters++;
      mutex_unlock(PCNT_mux);
      return i;
    }
  }
  // Nothing found.
  mutex_unlock(PCNT_mux);
  return -1;
}

// Allocate a hardware PCNT unit and its channel#0, configure them to count rising edges on /pin/,
// set up the glitch filter and the overflow callback.
// On success the hardware unit is left in "enabled, stopped, cleared" state: pcnt_unit_start() starts counting.
//
// /unit/          - slot (index to units[]), already claimed by count_claim_unit()
// /pin/           - GPIO to count pulses on
// /filter_cycles/ - glitch filter width in APB cycles [1..1023] or 0 to keep the filter disabled
//
// Returns ESP_OK or an error code. On error nothing is allocated.
//
static esp_err_t count_claim_hardware(int unit, unsigned int pin, unsigned int filter_cycles) {

  esp_err_t             err;
  pcnt_unit_handle_t    unit_handle = NULL;
  pcnt_channel_handle_t channel_handle = NULL;

  pcnt_unit_config_t unit_cfg = {
    .low_limit  = -1,                // Driver requires low_limit < 0. We never count down so this limit is never reached
    .high_limit = PCNT_OVERFLOW,     // Counter resets to 0 every 20000 pulses
  };

  pcnt_chan_config_t channel_cfg = {
    .edge_gpio_num  = (int)pin,      // pin where we count pulses
    .level_gpio_num = -1,            // don't use "control pin" feature
  };

  pcnt_event_callbacks_t callbacks = {
    .on_reach = count_overflow_callback,
  };

  if ((err = pcnt_new_unit(&unit_cfg, &unit_handle)) != ESP_OK)
    return err;

  if ((err = pcnt_new_channel(unit_handle, &channel_cfg, &channel_handle)) != ESP_OK)
    goto delete_unit;

  // Increase counter on positive edge, do nothing on negative edge
  if ((err = pcnt_channel_set_edge_action(channel_handle, PCNT_CHANNEL_EDGE_ACTION_INCREASE, PCNT_CHANNEL_EDGE_ACTION_HOLD)) != ESP_OK)
    goto delete_channel;

  // Glitch filter. The driver takes the value in nanoseconds and converts it back to APB cycles
  // as (APB_MHz * ns / 1000), rounding down. We convert cycles -> ns rounding up so the driver gets exactly
  // /filter_cycles/ back, i.e. the same register value the legacy pcnt_set_filter_value() was writing.
  if (filter_cycles) {
    pcnt_glitch_filter_config_t filter_cfg = {
      .max_glitch_ns = (uint32_t)((filter_cycles * 1000UL + APBFreq - 1) / APBFreq),
    };
    if ((err = pcnt_unit_set_glitch_filter(unit_handle, &filter_cfg)) != ESP_OK)
      goto delete_channel;
  }

  // Watch point at the high limit: generates an event every PCNT_OVERFLOW pulses.
  // Watch points and callbacks must be set up before pcnt_unit_enable()
  if ((err = pcnt_unit_add_watch_point(unit_handle, PCNT_OVERFLOW)) != ESP_OK)
    goto delete_channel;

  if ((err = pcnt_unit_register_event_callbacks(unit_handle, &callbacks, (void *)(uintptr_t)unit)) == ESP_OK) {
    if ((err = pcnt_unit_enable(unit_handle)) == ESP_OK) {

      pcnt_unit_clear_count(unit_handle);

      // Publish handles: from now on "show counters" and "count X clear" can access the hardware
      mutex_lock(PCNT_mux);
      units[unit].unit_handle = unit_handle;
      units[unit].channel_handle = channel_handle;
      mutex_unlock(PCNT_mux);

      return ESP_OK;
    }
  }

  pcnt_unit_remove_watch_point(unit_handle, PCNT_OVERFLOW);

delete_channel:
  pcnt_del_channel(channel_handle);
delete_unit:
  pcnt_del_unit(unit_handle);
  return err;
}

// Mark counter as "Stopped": read the final hardware counter value, store pulse count and measurement /interval/ (usec)
// in units[], then release the hardware PCNT unit (if any was attached to this slot)
//
static void count_release_unit(int unit, uint64_t interval) {

  pcnt_unit_handle_t    unit_handle;
  pcnt_channel_handle_t channel_handle;
  int                   count = 0;      // Content of a PCNT counter register

  MUST_NOT_HAPPEN(unit < 0  || unit >= COUNT_UNITS_MAX);

  mutex_lock(PCNT_mux);

  unit_handle = units[unit].unit_handle;
  channel_handle = units[unit].channel_handle;

  if (unit_handle) {
    pcnt_unit_stop(unit_handle);
    pcnt_unit_get_count(unit_handle, &count);
  }

  // counter total: Number_Of_Interrupts * Number_Of_Pulses_Per_Interrupt + count + 1 trigger pulse (if any)
  units[unit].count = units[unit].overflow * PCNT_OVERFLOW + (unsigned int)count + units[unit].been_triggered;
  units[unit].interval = interval;

  // Hide the hardware from the rest of the code
  units[unit].unit_handle = NULL;
  units[unit].channel_handle = NULL;

  if (units[unit].in_use) {
    units[unit].in_use = 0;
    units[unit].taskid = 0; // don't display irrelevant TaskID's: suspend/resume/kill on this ID will likely crash whole system
    --pcnt_counters;
  }
  mutex_unlock(PCNT_mux);

  // Nobody can see the handles anymore: safe to free hardware without holding the mutex
  if (unit_handle) {
    pcnt_unit_disable(unit_handle);                      // disables interrupts as well
    pcnt_unit_remove_watch_point(unit_handle, PCNT_OVERFLOW);
    pcnt_del_channel(channel_handle);
    pcnt_del_unit(unit_handle);
  }
}


// Read pulses count, calculates frequency and returns time interval during which measurement were made. Can be called on stopped
// or running counters. Stopped counters retain their values for futher reference via "show counters" shell command.
//
// /unit/     - IN:  slot number
// /freq/     - OUT: If not NULL: Pointer where calculated frequency will be stored
// /interval/ - OUT: If not NULL: Exact measurement time in microseconds
//
// Returns number of pulses counted
//
static unsigned int count_read_counter(int unit, unsigned int *freq, uint64_t *interval) {

  int          count = 0; // Content of a PCNT counter register
  unsigned int cnt = 0;   // Calculated total number of pulses counted (Number_Of_Interrupts * 20000 + count)
  uint64_t     tsta = 0;  // Total measurement time, usec

  MUST_NOT_HAPPEN(unit < 0  || unit >= COUNT_UNITS_MAX);

  // 1) Counter is running; reading a live counter will result in approximate values
  if (units[unit].in_use) {

    // read values only if it is counting counter. counters in "trigger" state read as 0.
    // Slot may be claimed but hardware is not attached yet (unit_handle == NULL): reads as 0 too
    if (!units[unit].trigger && units[unit].unit_handle) {
      pcnt_unit_get_count(units[unit].unit_handle, &count);              // current counter value ([0 .. 20000])
      // counter total:
      cnt = units[unit].overflow * PCNT_OVERFLOW +
            (unsigned int)count +
            units[unit].been_triggered;                                   // +1 pulse if was triggered
      tsta = q_micros() - units[unit].tsta;                               // microseconds elapsed so far (for the frequency calculation)
    }
  } else {
    // 2) Counter is stopped; values are already in units[]
    cnt = units[unit].count;                                  // Pulse count is calculated already for stopped counters
    tsta = units[unit].interval;                              // Total time spent by command is stored in units[unit].interval
  }

  if (freq)
    *freq = tsta ? (uint32_t)((uint64_t)cnt * 1000000ULL / tsta) : 0;

  if (interval)
    *interval = tsta;

  return cnt;
}

// Human-readable counter state
//
static const char *count_state_name(int unit) {

  MUST_NOT_HAPPEN(unit < 0  || unit >= COUNT_UNITS_MAX);

  return units[unit].in_use  ? (units[unit].trigger ? "<i>Trigger</>"
                                                    : "<g>Running</>")
                             : (units[unit].been_used ? "<o>Stopped</>"
                                                      : "Unused ");
}

// Clear counter(s) which was/are associated with given /pin/
// There may be more than 1 counter associated with given pin.
//
static int count_clear_counter(int pin) {
  int unit;
  mutex_lock(PCNT_mux);
  for (unit = (pcnt_unit < 0 ? 0 : pcnt_unit); unit < COUNT_UNITS_MAX; unit++) {
    if (units[unit].pin == pin && units[unit].been_used) {

      pcnt_unit_handle_t unit_handle = units[unit].in_use ? units[unit].unit_handle : NULL;

      if (unit_handle) {
        pcnt_unit_stop(unit_handle);
        pcnt_unit_clear_count(unit_handle);
      }

      units[unit].count = units[unit].overflow = 0;
      units[unit].interval = 0;

      if (units[unit].in_use) {
        units[unit].tsta = q_micros();
        if (unit_handle && !units[unit].trigger)
          pcnt_unit_start(unit_handle);
      } else {
        // its ok to clear pin,taskid & tsta on stopped counter
        units[unit].pin = 0;
        units[unit].taskid = 0;
        units[unit].tsta = 0;
      }
      q_printf("%% Counter #%u (%s state) has been cleared\r\n", unit, count_state_name(unit));
    }
  }
  mutex_unlock(PCNT_mux);
  return 0;
}


// This function blocks until at least 1 of 3 conditions is true:
//
// 1. A task notification SIGNAL_PIN is received (which is sent by a GPIO interrupt handler)
// 2.                     SIGNAL_TERM is received (which means user issued "kill" command)
// 3. A keypress is detected (not applicable for "background" commands)
//
// Returns /0/ when the further processing is better to be stopped
//         />0/  when it is ok to continue with counting.
// /0/ is returned when this function was interrupted by one of conditions above.
//
bool count_wait_for_the_first_pulse(unsigned int pin) {

  struct trigger_arg t = {          // argument for the ISR. iy is on the stack, but interrupt fires before it goes out of scope
    taskid_self(),
    pin
  };

  bool  ret = false,                // Return code. >0 everything is ok, a pulse has been received. 0=stop measurement, discard the result
        fg = is_foreground_task();  // Foreground task? if yes then we add possibility to interrupt it by a keypress

  uint32_t value = SIGNAL_TERM;     // Notification, (sent by an ISR (GPIO interrupt handler) or sent by the "kill" command)

  // Always install the GPIO isr service. Even if it was installed before.
  // The reason for calling it each time is to be sure that code will work as intended even if user sketch has uninstalled GPIO ISR service
  gpio_install_isr_service((int)ARDUINO_ISR_FLAG);
  gpio_set_intr_type(pin, GPIO_INTR_ANYEDGE);
  gpio_isr_handler_add(pin, count_pin_anyedge_interrupt, &t);
  gpio_intr_enable(pin);


  // Keeping TRIGGER_POLL >= PULSE_WAIT helps minimize number of calls to anykey_pressed()
#if TRIGGER_POLL < PULSE_WAIT
#   warning "Trigger poll interval is less than default measurement time. This can decrease frequency meter accuracy"
#endif

  // Wait for a notification:
  // SIGNAL_GPIO is sent by gpio ISR when pulse is received (and this is what we wait for actually)
  // SIGNAL_TERM is sent by command "kill" or (foreground tasks only) by pressing a key
  if (!fg)
    ret = task_wait_for_signal(&value, DELAY_INFINITE);
  else
    // foreground tasks can be interrupted by a keypress, so we poll console with TRIGGER_POLL interval.
    while( (ret = task_wait_for_signal(&value, TRIGGER_POLL)) == false) {
      if (anykey_pressed())
        break;
    }

  if (value == SIGNAL_TERM)
    ret = false; // cancel further processing

  gpio_isr_handler_remove(pin);

  return ret;
}

// Frequency meter / pulse counter main command
//"count PIN [DELAY_MS | trigger | filter NANOSECONDS]*"
//"count PIN clear"
//
static int cmd_count(int argc, char **argv) {

  unsigned int  pin;                 // Which pin is used to count pulses on?
  uint64_t      wait = PULSE_WAIT;   // Measurement time, in _milliseconds_. Default is 1000ms
  int           unit,                // Counter slot number (index to units[])
                i;                   // Index to argv
  bool          trigger = false;     // "trigger" keyword
  bool          filter = false;      // enable filtering
  unsigned int  filter_ns = 0;       // Filter value, nanoseconds (clamped to the supported range)
  unsigned int  filter_cycles = 0;   // Same value in APB cycles [1..1023]
  esp_err_t     err;

  // must be at least 2 tokens ("count" and a pin number)
  if (argc < 2)
    return CMD_MISSING_ARG;

  if (!pin_exist((pin = q_atol(argv[1], 255))))
    return 1; // arg1 is bad

  if (pin_isvirtual(pin))
    return 1;

  // "count X clear" command?
  if (argc > 2)
    if (!q_strcmp(argv[2],"clear"))
        return count_clear_counter(pin);

  // Read rest of the parameters: DURATION and/or keywords "trigger", "filter" and others
  // Options are parsed before any resources are allocated: no cleanup is needed on errors
  i = 1;
  while (++i < argc) {
    if (!q_strcmp(argv[i],"filter")) {
      short int low, high;               // min/max filter values, ns. calculated from APB frequency.

      MUST_NOT_HAPPEN(APBFreq == 0);

      // PCNT filter value register is 10-bit wide, with max value of 1023: the number is the "number of cycles of APB bus".
      // Naive reading of Espressif docs on PCNT makes you think that 1 APB cycle is 1/80MHz, i.e. 12.5ns; Experiments with ESP32, however
      // shows that APBFreq must be divided by 2 in order to get things working right.
      // /low/     - lowest possible value for a register, i.e. 1 APB cycle, (25ns if APB is at 80MHz)
      // /high/    - highest possible value, 1023 * 25 ns
      // /1000.0f/ - a scalefactor to convert MHz to ns
#define MAGIC_NUMBER 2
      low = (short int)(1000.0f * 1.0f / (float )(APBFreq/MAGIC_NUMBER) + 0.5f/* roundup */);
      high = (short int)(1023 * 1000.0f * 1.0f / (float )(APBFreq/MAGIC_NUMBER));
#undef MAGIC_NUMBER

      // numeric argument is expected after the "filter" keyword
      if (i + 1 >= argc || !isnum(argv[i + 1])) {
        HELP(q_printf("%% Pulse width in nanoseconds [%d .. %d] is expected\r\n"
                      "%% Time interval precision is %u ns; means %uns and %uns are the same\r\n", low, high, low, 5*low + 1, 6*low - 1));
        return CMD_MISSING_ARG;
      }

      // position to the next argument (a filter value "count 10 trigger filter VALUE")
      i++;

      // clamp filter value, convert it from nanoseconds to APB cycles (i.e. to 1..1023 range)
      // We do substract 1 from the divisor to compensate for roundup of /low/ we made before.
      // This eventually may lead to values > 1023
      filter_ns = q_atol(argv[i], 0);
      if (filter_ns < (unsigned int)low) filter_ns = low; else
      if (filter_ns > (unsigned int)high) filter_ns = high;
      if ((filter_cycles = filter_ns / (low - 1)) > 1023) filter_cycles = 1023;

      filter = true;

    } else
    if (!q_strcmp(argv[i],"trigger")) trigger = true; else
    if (!q_strcmp(argv[i],"infinite")) wait = COUNT_INFINITE; else
    if (isnum(argv[i])) wait = q_atol(argv[i], 1000);
    else
        return i; // unrecognized keyword argv[i]
  }
  ///////////////////////////////////////////////////////
  // Done processing command arguments.

  // Allocate new counter slot: find an index to units[] array which is free to use
  if ((unit = count_claim_unit()) < 0) {
    q_printf("%% <e>All %d counters are in use</>\r\n%% Use \"kill\" to free up counter resources\r\n", COUNT_UNITS_MAX - pcnt_unit);
    if (pcnt_unit > 0)
      HELP(q_printf("%% Or decrease the \"pcnt_unit\" variable: (\"var pcnt_unit %u\")\r\n",pcnt_unit - 1));
    return 0;
  }

  // Store counter parameters
  units[unit].pin = pin;
  units[unit].trigger = trigger ? 1 : 0;
  units[unit].filter_enabled = filter ? 1 : 0;   // these 2 are purely for "show counters"
  units[unit].filter_value = filter_ns;
  units[unit].interval = (wait == COUNT_INFINITE ? wait : wait * 1000ULL); // store planned time, update it with real one later

  // Allocate & configure hardware: PCNT unit, channel, glitch filter, overflow interrupt (every 20000 pulses)
  // Unit is enabled, stopped and cleared after this call
  if ((err = count_claim_hardware(unit, pin, filter_cycles)) != ESP_OK) {
    q_printf("%% <e>Failed to allocate a PCNT unit: %s</>\r\n", esp_err_to_name(err));
    if (err == ESP_ERR_NOT_FOUND)
      HELP(q_print("% All hardware PCNT units are busy (are they used by the sketch?)\r\n"));
    count_release_unit(unit, 0);
    return 0;
  }

  if (filter)
    VERBOSE(q_printf("%% PCNT filter is enabled: %u APB cycles (%u ns)\r\n", filter_cycles, filter_ns));

  q_printf("%% %s pulses on GPIO%d...", trigger ? "⏳ Waiting for" : "⌚ Counting", pin);
  if (is_foreground_task())
    HELP(q_print("(press <Enter> to abort)"));
  q_print(CRLF);

  // A "trigger" keyword. Wait until first pulse, then proceed normally
  if (trigger) {

    units[unit].been_triggered = count_wait_for_the_first_pulse(pin) ? 1 : 0;
    units[unit].trigger = 0;

    // interrupted by the "kill" or a keypress while was in waiting state?
    if (units[unit].been_triggered == 0) {
      q_print("% Interrupted\r\n");
      wait = 0;
    }
  }

  // Actual measurement is made here:
  if (wait) {
    // START
    units[unit].tsta = q_micros();              // record a timestamp in micro seconds
    pcnt_unit_start(units[unit].unit_handle);   // enable counter
    delay_interruptible(wait);                  // delay
    pcnt_unit_stop(units[unit].unit_handle);    // stop counting as soon as possible to get more accurate results, especially at higher frequencies
    wait = q_micros() - units[unit].tsta;       // actual measurement time in MICROSECONDS
    // STOP
  }

  // Free up resources associated with the counter: read the counter, calculate pulses count,
  // store calculated values & measurement interval (usec) in /units[]/ for later reference, 
  // release the hardware
  count_release_unit(unit, wait);

  // print measurement results.
  unsigned int freq;
  count_read_counter(unit,&freq,NULL);
  q_printf("%% %u pulses in approx. %llu ms (%u Hz, %u IRQs)\r\n", units[unit].count, units[unit].interval / 1000ULL, freq, units[unit].overflow);

  return 0;
}

// Display counters (stopped or running. information is retained on stopped counters)
// as a fancy table.
//
// This one is called from cmd_show(...)
//
static int cmd_show_counters(UNUSED int argc, UNUSED char **argv) {

  int i;
  unsigned int cnt, freq;
  uint64_t interval;

  // Fancy header
  q_print("<r>"
          "%PCNT|Pin|  Status |   TaskID   | Pulse count | Time, msec |Frequency |Filter,ns</>\r\n"
          "%----+---+---------+------------+-------------+------------+----------+---------\r\n");

  mutex_lock(PCNT_mux);
  for (i = 0; i < COUNT_UNITS_MAX; i++) {
    cnt = count_read_counter(i,&freq,&interval);

    q_printf("%%  %d |%3u| %s | 0x%08x | <g>%11u</> | %10llu | %8u | ",
                  i,
                  units[i].pin,
                  count_state_name(i),
                  (uintptr_t)units[i].taskid,
                  cnt,
                  interval / 1000ULL,
                  freq);
    if (units[i].filter_enabled)
      q_printf(" <i>%u</>\r\n", units[i].filter_value);
    else
      q_print("-off-\r\n");

  }

  if (pcnt_counters) {
    q_printf("%% %u counter%s %s currently in use\r\n",PPA(pcnt_counters), pcnt_counters == 1 ? "is" : "are");
    HELP(q_print("% Use the command \"<i>kill TASK_ID</>\" to stop a running counter\r\n"));
  }
  else
    q_print("% All counters are stopped\r\n");
  mutex_unlock(PCNT_mux);
  return 0;
}

#endif // #if COMPILING_ESPSHELL