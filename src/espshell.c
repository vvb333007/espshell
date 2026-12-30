/* 
 * This file is a part of the ESPShell Arduino library (Espressif's ESP32-family CPUs)
 *
 * Latest source code can be found at Github: https://github.com/vvb333007/espshell/
 * Stable releases: https://github.com/vvb333007/espshell/tags
 *
 * Feel free to use this code as you wish: it is absolutely free for commercial and 
 * non-commercial, education purposes.  Credits, however, would be greatly appreciated.
 *
 * Author: Viacheslav Logunov <vvb333007@gmail.com>
 */

// Hello, dear random programmer!
//
// The actual implementation lives in the .h files (scroll down to around line 299).
// This file only ties all modules together, defines globals, declares forward
// declarations, and processes user input.
//
// Flow: espshell_start() -> espshell_task() -> readline() -> espshell_command() -> repeat -+
//                                                ^_____________ REPL ____________________|
//
// During startup (CRT phase — before app_main(), before loop() and setup()),
// the C runtime executes a number of functions declared with
// "__attribute__((constructor))". The espshell_start() function itself is one of
// these constructors: it is executed automatically on startup and creates the
// espshell_task() ("ESPShell"), which runs the REPL. At this point the 
// FreeRTOS scheduler is not running: tasks are created but not executed.
// Later, when FreeRTOS scheduler start, the execution flow proceeds:
//
// (Everything below is done from ESPShell task)
// Before entering the REPL, ESPShell waits for the user sketch to initialize the
// Serial object. A valid Serial instance means the user can actually see our output.
// The main reason for this delay is that we do not want to fully start too early:
// when called by the CRT, before main(), the system is not yet fully initialized,
// and entering the REPL at that stage usually results in a crash.
//
// Once ESPShell enters the REPL, it reads user input, tokenizes it, looks up the
// requested command (commands are declared as "keyword arrays", see keywords.h
// and keywords_defs.h), and finally invokes the corresponding command handler.
// Command handlers are functions whose names start with "cmd_",
// e.g. cmd_exit() or cmd_wifi_up().
//
// Depending on user input, each command is executed either in the REPL task context
// ("foreground execution") or in the context of a separate task created by the
// shell specifically to handle that command ("background execution").
//
// The shell uses several "global" variables which are not truly global — they are
// declared as _Thread_local. These include (but are not limited to) the filesystem
// path (CWD), the current command directory, and the command "context"
// (task-specific data). As a result, each command handler is free to modify its
// own _Thread_local copies of these variables.
//
// Still reading this? Let's go through the code together.
// Find the espshell_start() function below and continue from there.
//
#define COMPILING_ESPSHELL 1

// -- Base #includes --

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <time.h>
#include <assert.h>
#include <stdatomic.h>

// Arduino-specific stuff
#include <Arduino.h>

// ESP-IDF config
#include "sdkconfig.h"

// FreeRTOS
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// ESP-IDF 
#include <soc/soc_caps.h>
#include <soc/gpio_struct.h>
#include <soc/pcnt_struct.h>
#include <soc/efuse_reg.h>
#include <hal/gpio_ll.h>
#include <driver/gpio.h>
#if ESP_IDF_VERSION_MAJOR < 6
#  include <driver/pcnt.h>
#else
#  include <driver/pulse_cnt.h>
#endif
#include <driver/uart.h>
#include <rom/gpio.h>
#include <esp_timer.h>
#include <esp_chip_info.h>
#include <esp_task_wdt.h>

// Low-level Xtensa and RISCV API
#ifdef __XTENSA__
#  include <xt_utils.h>
#elif __riscv
#  include <riscv/rv_utils.h>
#endif

// Arduino Core
#include <esp32-hal-periman.h>
#include <esp32-hal-ledc.h>
#include <esp32-hal-rmt.h>
#include <esp32-hal-uart.h>

// Filesystems
#include <sys/unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <fcntl.h>
#include <esp_vfs.h>
#include <esp_partition.h>
#include <esp_littlefs.h>
#include <esp_spiffs.h>
#include <esp_vfs_fat.h>
#include <diskio.h>
#include <diskio_wl.h>
#include <vfs_fat_internal.h>
#include <wear_levelling.h>
#include <sdmmc_cmd.h>

// Camera
#if WITH_ESPCAM
#  include <esp_camera.h>
#endif

#if __has_include("esp_private/esp_gpio_reserve.h")
#  include "esp_private/esp_gpio_reserve.h"
#elif __has_include("esp_gpio_reserve.h")
#  include "esp_gpio_reserve.h"
#else
#  warning "esp_gpio_reserve.h is not found, lets see if it will compile at all"
#endif

// Compile-time settings
#include "espshell.h"

// -- GCC-specific macros --
#pragma GCC diagnostic warning "-Wformat"

#if WITH_SPEED
#  pragma GCC optimize ("O2")            // Optimize for speed
#else
#  pragma GCC optimize ("Os")          // Optimize for size
#endif


#define xstr(s) ystr(s)
#define ystr(s) #s

// GCC-specific branch prediction optimization macros 
#undef likely
#undef unlikely
#define unlikely(_X)   __builtin_expect(!!(_X), 0)
#define likely(_X)     __builtin_expect(!!(_X), 1)

#define UNUSED __attribute__((unused))
#define INLINE inline __attribute__((always_inline))
#define NORETURN __attribute__((noreturn))
#define PRINTF_LIKE __attribute__((format(printf, 1, 2)))

#define MUST_NOT_HAPPEN( ... ) \
  do { \
    if ( unlikely(__VA_ARGS__) ) \
      must_not_happen(#__VA_ARGS__, __FILE__, __LINE__ ); \
  } while( false )

#if AUTOSTART
#  define STARTUP_HOOK __attribute__((constructor))
#else
#  define STARTUP_HOOK
#endif

// Enable VERBOSE(...) macro only when "Tools->Core Debug Level" is set to "Verbose"
//
#undef DEBUG
#if ARDUHAL_LOG_LEVEL == ARDUHAL_LOG_LEVEL_VERBOSE
#  define DEBUG 1
#  define VERBOSE( ... ) __VA_ARGS__ 
#else
#  define VERBOSE( ... ) do { /* Nothing here */ } while (false)
#endif


// -- Limits --
#define CONSOLE_UP_POLL_DELAY 1000     // 1000ms. How often to check if Serial is up
#define PWM_MAX_FREQUENCY 10000000     // Max frequency for PWM, 10Mhz. Must be below XTAL clock and well below APB frequency. 
#define MAX_PROMPT_LEN 16              // Prompt length ( except for PROMPT_FILES), max length of a prompt
#define MAX_PATH 256                   // max filesystem path len TODO: make in 1024 bytes long, keep filename at 255
#define MAX_FILENAME MAX_PATH          // max filename len (equal to MAX_PATH for now)
#define UART_DEF_BAUDRATE 115200
#define UART_RXTX_BUF 512              
#define I2C_RXTX_BUF 1024
#define I2C_DEF_FREQ 100000            

#define ESPSHELL_MAX_CNLEN 10          // Maximum length (strlen()) of a command name. This is for formatting of "?" command output
                                       // NOTE!! If you change this, make sure initializer string is changed too in question.h:help_command_list()

// Special pin names.
#define BAD_PIN    255 // Don't change! Non-existing pin number. 
#define UNUSED_PIN  -1 // Don't change! A constant which is used to initialize ESP-IDF structures field, a pin number, when 
                       // we want to tell ESP-IDF that we don't need / don't use this structure field. (see count.h)

// Number of pins available
#define NUM_PINS SOC_GPIO_PIN_COUNT

// Number of UARTs available
#define NUM_UARTS SOC_UART_NUM

// Prompts used by command subdirectories.
// Must be not longer than MAX_PROMPT_LEN, except for PROMPT_FILES which can be up to MAX_PATH
#define PROMPT "esp32#>"                // Main prompt
#define PROMPT_I2C "esp32-i2c%u>"       // I2C prompt
#define PROMPT_SPI "esp32-spi%u>"       // SPI prompt
#define PROMPT_UART "esp32-uart%u>"     // UART prompt
#define PROMPT_SEQ "esp32-seq%u>"       // Sequence (RMT) subtree prompt
#define PROMPT_FILES "esp32#(%s📁 %s%s)>"  // File manager prompt (format string is /color tag/, /current working directory/, /color tag/)
#define PROMPT_SEARCH "Search🔎: "        // History search prompt
#define PROMPT_ESPCAM "esp32-cam>"      // ESPCam settings directory
#define PROMPT_ALIAS "esp32-alias>"     // Alias editing directory.
#define PROMPT_WIFISTA "esp32-sta>"     // WiFi STA
#define PROMPT_WIFIAP "esp32-ap>"       // WiFi SoftAP
#define PROMPT_NVS "esp32-nvs(📁 /%s)>"     // NVS editor/viewer

// -- Miscellaneous forwards, which can not be otherwhise resolved by rearrangement of #includes below

void STARTUP_HOOK espshell_start();
static bool task_wait_for_signal(uint32_t *sig, uint32_t timeout_ms); 
static INLINE bool is_foreground_task();             
static inline bool uart_isup(unsigned char u);       
static bool __attribute__((const)) is_valid_address(const void *addr, unsigned int count); 
static int q_strcmp(const char *, const char *);
static int PRINTF_LIKE q_printf(const char *, ...);
static int q_print(const char *);
static NORETURN void must_not_happen(const char *message, const char *file, int line);
#if WITH_TIME
static int8_t time_month_by_name(const char *name);
#endif
static int   files_touch(const char *);
static FILE *files_fopen(const char *, const char *);
static void files_fclose(FILE *);
static bool pin_is_input_only_pin(int pin);
static bool inline __attribute__((const)) pin_isreal(unsigned int const pin);
static bool inline __attribute__((const)) pin_isvirtual(unsigned int const pin);
static bool pin_exist(unsigned int pin);
static bool pin_exist_silent(unsigned int pin);
static bool pin_is_reserved(unsigned char pin);
static bool pin_can_wakeup(uint8_t pin);

static bool nv_save_config(); // saves sensitive espshell information: hostid and timezone
static const struct keywords_t *change_command_directory(uintptr_t,const struct keywords_t *,const char *,const char *text);

// declared in userinput.h
static int userinput_read_ctype(int     argc,      // IN
                                char  **argv,      // IN
                                int     start,     // IN
                                size_t *size0,     // OUT
                                bool   *is_str,    // OUT
                                bool   *is_blob,   // OUT
                                bool   *is_signed, // OUT
                                bool   *is_float,  // OUT
                                size_t *arr_cnt    // OUT
                                );


#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 3, 0)
extern bool esp_gpio_is_pin_reserved(unsigned int gpio);
#else
static INLINE bool esp_gpio_is_pin_reserved(unsigned int gpio) {
  return esp_gpio_is_reserved(1ULL << gpio);
}
#endif

// -- Globals & constants

// "Context": a user-defined value (either a number or a pointer) that is set by
// change_command_directory() when switching to a new command subtree.
//
// This is how a command like "uart 1" passes its argument (the number 1) to
// subtree commands such as "write" or "read".
//
// Used to store things like: sequence numbers, UART/I2C interface indices,
// pointers to alias tables, NVS partition names, and potentially other data.
//
// NOTE: This is a thread-local variable.
//
static _Thread_local uintptr_t Context = 0;

typedef __typeof__(Context) context_t;

// Macros to set/get Context values. This is just a plain C cast,
// so only pass simple types (scalars or pointers).

#define context_get()        (Context)                         // Get Context as is (no typecasting)
#define context_get_uint()   ((unsigned int )Context)          // Get Context as an unsigned value
#define context_get_int()    ((int )Context)                   //                a signed value
#define context_get_ptr(_Tn) ((_Tn *)Context)                  //                a pointer to a type name _Tn
#define context_set(_New)    { Context = (context_t)_New; }    // Set new value


// Currently active prompt. It is shared between tasks, but only
// foreground tasks are allowed to modify it.
//
static const char * prompt = PROMPT;

// Prompts are module-local, usually implemented as a static buffer
// e.g.  static char prompt_abc[32];
//
static void prompt_set(const char *new_prompt) {
  if (is_foreground_task())
    prompt = new_prompt ? new_prompt : PROMPT;
}

//
//
static inline const char *prompt_get() {
  return prompt;
}


// .inc files contain the same variables as belolw but with all text translated to Russian (UTF-8)
#if WITH_LANG
#  include "lang/espshell_messages_ru.inc"
#else
static const char *Failed =
    "% <e>Failed</>\r\n";

static const char *Error_I2C_Down =
    "%% I2C%u is down. Use the \"up RX TX FREQ\" command to initialize it.\r\n";

static const char *Error_UART_Down =
    "%% UART%u is down. Use the \"up RX TX SPEED\" command to initialize it.\r\n";

static const char *Error_Arg =
    "%% <e>Invalid %u%s argument (\"%s\")</>\r\n";

static const char *Error_Missing_Arg = 
    "%% <e>Wrong number of arguments. Help page: \"? %s\" </>\r\n";

static const char *Error_Command_Not_Found =
    "%% <e>\"%s\": command not found</>\r\n"
    "%% Type \"?\" to show the list of commands available\r\n";

static const char *Command_Finished = 
    "\r\n% Finished: \"<i>";

static const char *Task_Started = 
    "%% Background task started (core %u)\r\n"
    "%% Copy/paste \"<i>kill %p</>\" to abort\r\n";

static const char *Task_StartedANY = 
    "%% Background task started\r\n"
    "%% Copy/paste \"<i>kill %p</>\" to abort\r\n";

#if WITH_HELP
// "\033[H\033[2J%\r\n"
static const char *WelcomeBanner =
    "\r\n"
    "% ESPShell " ESPSHELL_VERSION "\r\n"
    "% Type '?' and press <Enter> for help\r\n"
    "% Press <Ctrl+L> to clear the screen, enable colors, and display the tip of the day\r\n";

static const char *Bye =
    "% Sayonara!\r\n";


static const char *MultipleEntries =
    "% Processing multiple paths.\r\n"
    "% Not what you want? Try using quotes around paths with spaces.\r\n";

static const char *VarOops =
    "<e>% Oops :-(</>\r\n"
    "% No registered variables to play with.\r\n"
    "% Try this:\r\n"
    "%  <i>1. Add <include \"espshell.h\"> to your sketch</>\r\n"
    "%  <i>2. Use the \"convar_add()\" macro to register your variables</>\r\n"
    "%\r\n"
    "% Once registered, variables can be manipulated using the \"var\" command\r\n"
    "% while your sketch is running.\r\n";
#endif // WITH_HELP

#endif

// -- Actual ESPShell code #included here --

// 1. Common macros used by/with keywords trees
#include "keywords_defs.h"      

// 2. Console abstraction layer: provides a generic read/write interface
// for UART and USB CDC, and can be replaced with other implementations
// to support additional devices.
#include "console.h"

// 3. qLib: utility functions such as q_printf(), string-to-number conversions,
// mutexes, memory management, and other core functionality.
// Must be included before anything else.
#include "qlib.h"

// 4. A very old (but refactored) version of editline, probably from the 1980s.
// Works well and is rock solid :)
#include "editline.h"

// 5. All command trees
#include "keywords.h"

// 6. Userinput tokenizer and the reference counter
#include "userinput.h"          

static argcargv_t *AA = NULL;   // only valid for foreground commands;
                                // used to access raw user input, mainly by alias code
                                // NOTE: not thread-safe
static int espshell_command(char *p, argcargv_t *aa);


// 5. ESPShell core
//
// The shell consists of a set of .h files that contain the actual implementation.
// A long time ago, ESPShell was a single-file project. As it grew to ~300 KB,
// it was split into modules that are simply included here.
//
// I could not find a way to place .c files in the sketch directory and prevent
// the IDE from compiling them (they are intended to be #included, not built
// as separate translation units), so I renamed them to .h
//
// Rearranging everything into a classic module.c / module.h layout would add
// a lot of boilerplate (interfaces, forward declarations, non-static functions,
// etc.), so this structure is kept as-is.
//
#include "convar.h"             // code for registering/accessing sketch variables
#include "task.h"               // main shell task, async task helper, misc. task-related functions
#include "sequence.h"           // RMT component (sequencer)   
#include "cpu.h"                // cpu-related command handlers  
#include "pwm.h"                // PWM component
#include "pin.h"                // GPIO manipulation
#if ESP_IDF_VERSION_MAJOR < 6
#  include "legacy/count.h"     // Pulse counter / frequency meter, Arduino Core 3.x.x,  legacy driver, well tested
#else
#  include "count.h"            // Pulse counter / frequency meter, Arduino Core 4.x.x., new PCNT driver, minimal testing
#endif

#include "i2c.h"                // i2c generic interface
#include "spi.h"                // spi generic interface. Not functional, unused
#include "uart.h"               // uart generic interface
#if WITH_TIME
#  include "time0.h"            // RTC. Set/query: time and timezone
#endif
#include "misc.h"               // misc command handlers which do not fit any other files
#include "filesystem.h"         // file manager
#include "nvs0.h"               // NVS editor/viewer
#include "memory.h"             // memory component
#include "espcam.h"             // camera support

#if WITH_ALIAS
#  include "alias.h"            // Aliases
#  include "ifcond.h"           // commands "if" and "every"
#endif

#if WITH_WIFI
#  include "wifi0.h"             // WiFi access point and WiFi client (station)
#endif


// 6. These two must be included last as they are supposed to call functions from every other module
#include "show.h"               // "show KEYWORD [ARG1 ARG2 ... ARGn]" command
#include "question.h"           // cmd_question(), context help handler and help pages


// Command directory switcher.
// Called from cmd_uart_if(), cmd_i2c_if(),cmd_seq_if() and others to set a new command list 
// (command directory); 
// Displays user supplied text,  returns a pointer to the keywords tree used before
//
static const struct keywords_t *change_command_directory(
                                    uintptr_t context,            // An arbitrary number which will be stored until next directory change
                                    const struct keywords_t *dir, // New command list 
                                    const char *prom,             // New prompt
                                    const char *text) {           // User-defined text which will be displayed after entering new directory
  static uint8_t count = 0;                                    
  const struct keywords_t *old_dir;

  // Save user-supplied Context into thread-local variable
  context_set(context);
  old_dir = keywords_get();
  // Set a new pointer to currently used keywords array; set the prompt
  keywords_set_ptr(dir);
  prompt_set(prom);

  if (text && count < 3) {
    count++;
    HELP(q_printf(Subdir_message, text));
  }

  return old_dir;
}


// Display espshell error code in a human-readable form
//
static void espshell_display_error(int ret, int argc, char **argv) {
    
  MUST_NOT_HAPPEN(argc < 1);

  // Handler complains about an argument past the end of argv: something is missing
  if (ret >= argc)
    ret = CMD_MISSING_ARG;

  // ret>0 ? ret is the index of a failed argv
  if (ret > 0) q_printf(Error_Arg, NEE(ret), argv[ret]); else
  if (ret == CMD_MISSING_ARG) q_printf(Error_Missing_Arg, argv[0]); else
  if (ret == CMD_NOT_FOUND) q_printf(Error_Command_Not_Found, argv[0]); else {

    // Keep silent on other error codes which are <=0 :
    // CMD_FAILED return code assumes that handler did display error message before returning CMD_FAILED
    // CMD_SUCCESS (i.e. zero) assumes that handler did display its execution result
  }
}  


// Helper task that runs cmd_* handlers in the background.
//
// When the user enters, for example, the command "pin 8 up high", the corresponding
// handler (cmd_pin()) is invoked directly by the espshell_command() parser, and the
// entire execution happens in the loop() task context.
//
// Long story short:
//
// If the user requests background execution by appending "&" as the last argument
// to a command (e.g. "pin 8 up high &"), exec_in_background() is called instead.
// It creates a new task (amp_helper_task()) which then executes the "real" command
// handler stored in aa->gpp.
//
static void amp_helper_task(void *arg) {

  int ret = -1;
  MUST_NOT_HAPPEN(arg == NULL);

  struct helper_arg *ha = (struct helper_arg *)arg;
  argcargv_t *aa = ha->aa;
  //const char *old_prompt = ha->prompt;

  // /Context/, /Cwd/ and /keywords/ are _Thread_local variables and must be inherited, i.e. set by the task:
  context_set(ha->context);
  keywords_set_ptr(ha->keywords);
  files_set_cwd(ha->cwd);          // sets /Cwd/ but does not set prompt (bg task!) 
  if (ha->cwd)
    q_free(ha->cwd);               // was strdup()ed in ha_get()
  ha_put(ha);                      // return helper_arg to the pool

  // aa->gpp points to actual command handler (e.g. cmd_pin for command "pin"); aa->gpp is set up
  // by command processor (espshell_command()) according to first keyword (argv[0])
  if (aa) {

    MUST_NOT_HAPPEN(aa->gpp == NULL);

    ret = (*(aa->gpp))(aa->argc, aa->argv);

    q_print(Command_Finished);
    userinput_show(aa); // display command name and arguments.
    q_print("\"</>: "); // on purpose.
    
    if (ret != 0)
      espshell_display_error(ret, aa->argc, aa->argv);
    else
      q_print("Ok!\r\n");
  }
  
  // its ok to unref null pointer
  userinput_unref(aa);
  
  task_finished();
}

// Executes commands in the background (commands whose names end with '&').
// The command is a parsed user input (argcargv_t).
//
// This is done by starting a separate task that actually executes the command
// (amp_helper_task()).
//
// helper_arg is populated with per-task variables and passed to the task so it
// can initialize (inherit) its task-local state. The same mechanism is used by
// alias_helper_task() (see alias.h).
//
static int exec_in_background(argcargv_t *aa_current) {

  task_t id;
  int8_t core = shell_core;
  struct helper_arg *ha = ha_get();

  MUST_NOT_HAPPEN(aa_current == NULL);

  if (ha == NULL) {
    q_print("% ha_get() failed. No memory?\r\n");
    return 0;
  }

  //increase refcount on argcargv because it is going to be used by an async task and
  // we want this memory remain allocated after this command finishes
  userinput_ref(aa_current);
  ha->aa = aa_current;

  if (aa_current->has_core)
    core = aa_current->core;


  // Start an async task. If the user does not specify a core,
  // pin it to the same core on which ESPShell is running.
  //
  if ((id = task_new(amp_helper_task, ha, aa_current->argv[0], core)) == NULL) {
    q_print("% <e>Can not start a new task. Resources low? Adjust STACKSIZE macro in \"espshell.h\"</>\r\n");
    userinput_unref(aa_current);
    ha_put(ha);
  } else {
    // Update task priority if requested    
    if (aa_current->has_prio)
      task_set_priority(id, aa_current->prio);

    // Hint the user on how to stop a background command. If help is disabled,
    // they need to use "show tasks" to find task IDs.
    if (core < 0) {
      HELP(q_printf(Task_StartedANY, id));
    } else {
      HELP(q_printf(Task_Started, core, id));
    }
  }
  return 0;
}


// Parse and execute: the main ESPShell user input processor.
// User input - an ASCIIZ string - is passed to this processor as-is. A pre-parsed
// argcargv_t can be passed as the second argument; in that case, the first argument
// must be NULL.
//
// 1. Split user input /p/ into tokens. Token #0 is the command; the remaining tokens
//    are command arguments.
// 2. Look up the corresponding entry in the keywords[] array (command name and
//    argument count must match).
// 3. Invoke the matching callback, optionally in a newly created task context
//    (for commands ending with "&").
//
// /p/  - User input as returned by readline(). Must point to writable memory.
// /aa/ - Must be NULL if /p/ is not NULL. Must be a valid pointer if /p/ is NULL.
//        Used to execute input that has already been parsed (see alias.h).
//
// Returns:
//   0   on success
//  -1   if the argument count does not match (missing argument)
//  >0   the index in argv[] of the failed or problematic argument
//  <-1  an error. but keep silent
//
// espshell_command() propagates the return code from the underlying
// command handler (callback).
//
static int
espshell_command(char *p, argcargv_t *aa) {
  
  int bad = CMD_FAILED;

  // /keywords/ is thread-local: it is NULL when called from a sketch task (espshell_exec()) or from an "ifcond" alias
  if (keywords_get() == NULL)
    keywords_set(main);

  // _One_ of function arguments MUST be NULL:
  MUST_NOT_HAPPEN(((aa != NULL) && (p != NULL)) || ((aa == NULL) && (p == NULL)));
  
  // got ascii string to process?
  // if we got only /aa/ but /p/ is NULL then we execute /aa/ and don't update history:
  // this behaviour is needed for "exec ALIAS_NAME"
  //
  // if we got only /p/ and /aa/ is NULL then /aa/ is created from /p/, and history is updated:
  if (p) {

    userinput_strip(p);

    // Empty command
    if (p[0] == '\0')
      goto free_p_and_exit;

    // Skip strings starting with "//" - these are comments. Comments can only occupy whole line,
    // and can not be added at the end of a command. 
    if (p[0] == '/' )
      if (p[1] == '/')
        goto free_p_and_exit;

    // Make a history entry, if history is enabled (default)
    if (History)
      history_add_entry(p);

    // Tokenize user input, create /aa/. 
    // This will destroy contents of /p/ : its whitespace will be replaced with '\0's
    // The argcargv_t structure will be allocated and populated by the tokenizer
    if ((aa = userinput_tokenize(p)) == NULL) {
free_p_and_exit:
      q_free(p);
      return 0;
    }
  }

  // Process the trailing "&" keyword ("background execution"), if present.
  // Example command:
  //   "esp32#> pin 2 high delay 100 low delay 100 loop infinite &"
  //
  // The "&" token is stripped, and the corresponding command is executed
  // in the background.
  //
  // NOTE: There is one exception: commands entered while in alias editing
  // mode ("esp32-alias>") are NOT stripped and are NOT executed in the
  // background, even if they end with "&". In alias editor mode, all user
  // input is simply stored and processed later when the alias is executed.
  // TODO: move to process_amp()
  if (aa->argv[aa->argc - 1][0] == '&') {
#if WITH_ALIAS      
    // An "&" symbol in alias editing mode should not be stripped or be translated for background exec:
    // it is done by alias code
    if (keywords_get() != KEYWORDS(alias))
#endif      
    {
      // NOTE:
      // Accessing argv[x][1] is safe because there are no empty-value argvs. If argv[x] exists, then
      // it is guaranteed to be at least 1 character long not counting for the terminating `\0`
      //
      char *p = &aa->argv[aa->argc - 1][1];
      
      // Accept priority and cpu core values if extended &-syntax was used:
      // &10  - set priority to 10
      // &5.0 - set core to PRO_CPU (core #0)  and the priority to 5
      // &5.  - set core to NO_AFFINITY and the priority to 5
      // &.1  - set core to APP_CPU (core #1)
      // &.0  - set core to PRO_CPU (core #0)
      // &.   - set core to NO_AFFINITY and the priority to 5
      //
      // If priority value is out of range, then behave like no priority was read at all
      if (*p) {
        // do we have a dot? if yes, then core number follows the dot.
        // replace the '.' with '\0' so q_atoi() can read it
        char *dot;
        if ((dot = (char *)q_findchar(p,'.')) != NULL) // TODO: make q_findchar to be a non-const!
          *dot = '\0';
        // workaround cases where priority value is missing ( like "&.1")
        if (*p) {
          // Read the priority value
          aa->prio = q_atoi(p, TASK_MAX_PRIO + 1);
          if (aa->prio >= TASK_MAX_PRIO + 1)
            q_print("% Priority must be in range [" xstr(TASK_MIN_PRIO)".." xstr(TASK_MAX_PRIO)"\r\n");
          else
            aa->has_prio = 1;
        }

        // Is there a dot "." after the "&" somewhere?
        if (dot) {
          // Do we have anything after the dot?
          // If yes - interpret it as a Core number. Otherwise interpret is as tskNO_AFFINITY
          //
          if (dot[1])
            aa->core = q_atoi(dot + 1, portNUM_PROCESSORS); // Read core number
          else
            aa->core = -1;                                  // Core number == ANY
          if (aa->core >= portNUM_PROCESSORS)
            q_printf("%% This CPU has only %u core%s (numbered starting from 0)\r\n", PPA(portNUM_PROCESSORS));
          else
            aa->has_core = 1;
        }
      }
      // Nothing but "&" was entered. Keep /argc/ intact: this /aa/ may belong to an alias and can be executed again
      if (aa->argc < 2) {
        q_print("% Command name is expected before the \"&\"\r\n");
        userinput_unref(aa);
        return CMD_FAILED;
      }
      aa->has_amp = 1;
      aa->argc--; // remove "&XX.YY"
    }
  } // if "&"

  // Find a handler if not found yet
  if (!aa->gpp) 
    if ((bad = userinput_find_handler(aa)) != 0)
      goto unref_and_exit; // command not found?


  // Execute a background command
  if (aa->has_amp) {
    AA = NULL;
    // create a task and call the handler from that task context
    bad = exec_in_background(aa);
  } else {
  // Execute a foreground command
    AA = aa; // Temporary store pointer to the current aa: it is used exclusively when in alias editing mode
             // NOTE: don't use this pointer for anything except alias editing, it is volatile!

    // call command handler directly
    bad = aa->gpp(aa->argc, aa->argv);
  }

unref_and_exit:
  // Display errors if any
  if (bad != 0)
    espshell_display_error(bad,aa->argc,aa->argv);

  // Decrease aa's reference counter, display error code if any and exit
  // Normally, refcounter is 1, so aa is removed as part of unref(). However, aliases have their refcounter > 1 so
  // aa's of the alias are kept intact and thus can be reused
  //
  userinput_unref(aa);

  return bad;
}


// Execute an arbitrary shell command(s)
// Returns 0 if everything was ok. Returns a failed command number: for single-command strings this value is always 1
// For multicommand strings, like "commanda \n commandb \n commandc" returns number 1..3 if there were errors
//
int espshell_exec(const char *p) {

  char *c, *c0, *nl, *sub;

  int ret = 0, err, line_no = 1;

  if (NULL == ( c = c0 = q_strdup(p, MEM_TMP)))
    return -1;
    
  while (*c) {
    if (NULL != (nl = q_findchar(c, ';'))) 
      *nl = '\0';
    else
    if (NULL != (nl = q_findchar(c, '\n')))
      *nl = '\0';

    if (NULL == ( sub = q_strdup(c, MEM_TMP))) {
      q_free(c0);
      return -1;
    }

    err = espshell_command(sub, NULL);
    if (err != 0 && ret == 0)
      ret = line_no;

    if (nl == NULL)
      break;

    c = nl + 1;

    line_no++;
  }

  q_free(c0);
  return ret;
}

// TODO: implement!
bool espshell_exec_finished() {
  return true;
}


// Despite the name, this function can be called multiple times.
// Its job is to run a bunch of module-level "init" functions.
// Some inits run automatically via __attribute__((constructor)),
// but a few need to be kicked off manually — that's what this does.
//
// Typically used for things that should only run once (like
// convar setup or memory allocations) but can't be done inside
// a constructor for one reason or another.
//
static  void espshell_initonce() {

  static bool inited = false;

  if (!inited) {
    VERBOSE(q_rom_printf("%% Init once\r\n"));
    inited = true;

    // Set default prompt: e.g. "esp32#>"
    prompt = PROMPT;

    // Add internal shell variables
    convar_add(ls_show_dir_size);  // enable/disable dir size counting for "ls" command
    convar_add(pcnt_unit);         // PCNT unit which is used by "count" command
    convar_add(bypass_qm);         // enable/disable "?" as a context help hotkey
    convar_add(bs_del);           // treat 0x7f code as a backspace, not delete
    convar_add(bypass_va);         // disable address checks, qlib.h
    convar_add(tbl_min_len);       // buffers whose length is > printhex_tbl (def: 16) are printed as fancy tables
    convar_add(ledc_res);          // Override PWM duty cycle resolution bitwidth: Duty range is from 0 to (2**ledc_res-1)
    convar_add(pwm_ch_inc);        // 1 or 2: hop over odd or even channel numbers.
#if WITH_ESPCAM
    convar_add(cam_ledc_chan);  // Avoiding interference: LEDC channels used by ESPCAM for generating XCLK
    convar_add(cam_ledc_timer);    // Avoiding interference: ESP32 TIMER used by ESPCAM
#endif
    convar_add(s_dump_lim);    // Maximum allowed "show memory ADDRESS" size in KiB
    convar_add(Break_key);     // BREAK code for UART TAP mode (Ctrl+C by default, code == 3)


    // Register OOM callback
    heap_caps_register_failed_alloc_callback(out_of_memory_event); // declared in memory.h
  }
}


// ESPShell main task.
// Handles user input by calling espshell_command(), the command processor.
// Only one shell task can run at a time.
// Appears in the "show tasks" list as "ESPShell".
//
// Argument behavior:
//   - non-zero: fork into a new task
//   - zero:     enter the REPL
//
// Can also be called directly with a zero argument to run the REPL
// in the context of the calling task.
//
static void espshell_task(const void *arg) {

    // The prompt is a global pointer; the actual buffers are owned by the callers.
    // Only foreground tasks are allowed to change it, so background
    // events, aliases, etc. cannot unexpectedly modify the prompt.
    prompt = PROMPT; 

  // arg is not NULL - first time call: start the task and return immediately
  if (arg) {

    MUST_NOT_HAPPEN (shell_task != NULL);

    // it is too early for the q_print() : UART driver is not yet initialized.
    HELP(q_rom_printf("%% Spawning the shell task..\r\n"));

    // Scheduler is not yet started but we can postpone task startup
    if ((shell_task = task_new(espshell_task, NULL, "ESPShell", shell_core)) == NULL) {
      q_rom_printf("%% ESPShell failed to start its task\r\n");
    }
    HELP(q_rom_printf("%% Main ESPShell task queued, waiting for FreeRTOS scheduler..\r\n"));
  } else {
    // arg is NULL - we were called by task_new() and we are running as separate process now.
    // shell_task is our task_id, shell_prio is our task priority and shell_core is the CPU core we are 
    // running on.
    //
    // Wait until user code calls Serial.begin() or otherwise initializes Serial, disable Task Watchdogs for
    // IDLE tasks and for the loop()

    // Set default command directory (i.e. "main")
    keywords = KEYWORDS(main);

    while (!console_isup())
      q_delay(CONSOLE_UP_POLL_DELAY);
    
#if ESP_IDF_VERSION > ESP_IDF_VERSION_VAL(5, 5, 4)
    // https://github.com/espressif/esp-idf/issues/18849
    heap_caps_monitor_local_minimum_free_size_start();
#endif

#if DISABLE_TWDT
    // Disable TaskWatchdog
    // We can't just unsubscribe IDLE0 and IDLE1 - if we do so then console will be flooded
    // with error messages ("you can't feed this dog, you are not subscribed"). So instead we deinit
    // TWDT subsystem completely.
    HELP(q_print("% Disabling TWDT\r\n"));
    esp_task_wdt_deinit();
#endif

    // Check if Arduino's loop() task is already started. It must be
    if (taskid_arduino_sketch() == NULL) {
      q_print("% <i>Console is initialized but Arduino loop() task is not started?!</>");
      shell_prio = 1; // a bit above the IDLE0/IDLE1 tasks
    } else {
      int prio;
      taskid_remember(taskid_arduino_sketch()); // TBR

      // Check if our task priority is higher than that of the loop() task, so shell remains responsive
      // even if loop() does not yield() and we are running on the same core
      //
      if ( shell_prio <= (prio = task_get_priority(taskid_arduino_sketch()))) {
        shell_prio = prio + 1;
        task_set_priority(shell_task, shell_prio);
        HELP(q_printf("%% Shell task priority has been raised to %u\r\n", shell_prio));
      }
    }

    // Read some startup data from nvram (if available)
    HELP(q_print("% Reading saved configuration (NVS)\r\n"));
    nv_load_config();

    HELP(q_print(WelcomeBanner));
    console_flush();

    // The main REPL : read & execute commands until "exit ex" is entered
    //
    while (!Exit) {
      char *line = readline(prompt ? prompt : "<null>");
      if (line)
        // Still reading comments? Lets go to big and fat espshell_command()
        espshell_command(line, NULL); // frees /line/
      else
        // if readline() starts to fail, we risk to end up in a spinloop, starving IDLE0 or IDLE1 tasks
        // let tasks with LOWER priority to execute
        q_yield();  
    }

    // Display "Sayonara!" banner
    HELP(q_print(Bye));

    // TODO: work around the case when REPL was executing in a user sketch context (not a separate task)
    // Make espshell restart possible
    Exit = false;
    shell_task = NULL;

    task_finished();
    // UNREACHABLE
  }
}

// Check if ESPShell's task is already started
//
static INLINE bool espshell_started() {
  return shell_task != NULL;
}


// Start ESPShell
// ESPShell does not support multiple instances! 
// Normally (AUTOSTART == 1), it starts automatically. With autostart disabled, ESPShell can
// be started by calling espshell_start().
//
// This function can be used to restart the shell after it was terminated
// by the "exit ex" command.
//
void STARTUP_HOOK espshell_start() {

  // Early shell init: can be called multiple times but does its job only once
  espshell_initonce();

  // espshell_task() is the task function (it serves as the main ESPShell task AND as a task spawner).
  // Here we call espshell_task() with a non-zero argument.
  // Its behavior depends on the argument:
  //   - non-zero: autostart mode (run itself as a separate FreeRTOS task)
  //   - zero:     enter the REPL
  //
  if (espshell_started())
    HELP(q_print("% ESPShell is already running, exiting\r\n"));
  else {
    // Still reading comments? Next stop is espshell_task()
    espshell_task((const void *)1);
  }
}


// Static assert section is here, because at this point we have all files included
// so we can reference any #define or variable
//

#ifdef ESP_SLEEP_WAKEUP_VBAT_UNDER_VOLT  
_Static_assert(ESP_SLEEP_WAKEUP_VBAT_UNDER_VOLT == 14, "cpu.h code review is required");
#endif
_Static_assert(ESP_RST_CPU_LOCKUP == 15, "cpu.h code review is required");
#if WITH_VAR || WITH_NVS
_Static_assert(sizeof(unsigned long long) == 8, "Code review is required");
_Static_assert(sizeof(signed long long) == 8, "Code review is required");
_Static_assert(sizeof(unsigned short) == 2, "Code review is required");
_Static_assert(sizeof(unsigned char) == 1, "Code review is required");
_Static_assert(sizeof(signed short) == 2, "Code review is required");
_Static_assert(sizeof(unsigned int) == 4, "Code review is required");
_Static_assert(sizeof(signed char) == 1, "Code review is required");
_Static_assert(sizeof(signed int) == 4, "Code review is required");
_Static_assert(sizeof(float) == 4, "Code review is required");
#endif
#if WITH_FS
_Static_assert(sizeof(mountpoints[0].label) >= 17, "filesystem.h code review is required");
#endif
#if WITH_NVS
_Static_assert((NVS_TYPE_U8 == 0x01) && (NVS_TYPE_I32 == 0x14), "nvs0.h code review is required");
#endif
#if WITH_WIFI
_Static_assert(WIFI_CIPHER_TYPE_UNKNOWN == 12, "wifi0.h code review is required");
#endif






// Code below requires "-Wl,--wrap=phy_printf -Wl,--wrap=wifi_log" in ESP32-S3 linker script file
// which is normally found in ...Arduino15\packages\esp32\tools\esp32s3-libs\VERSION\flags\ld_flags
//
#if 0

extern void phy_printf(const char *, ... );
extern void wifi_log(int x, int y, int z, const char *format, ...);
extern void __real_wifi_log(int x, int y, int z, const char *format, ...);
extern int ets_printf(const char *, ... );
extern int g_log_level;

static IRAM_ATTR void phy_printfv(const char *format, va_list arg) {

  char buf[2*128 + 1];
  char *temp = buf;
  uint32_t len;
  
  va_list copy;

  // make fake vsnprintf to find out required buffer length
  va_copy(copy, arg);
  len = vsnprintf(NULL, 0, format, copy);
  va_end(copy);

  if (len > 0) {
    if (len >= sizeof(buf))
      len = sizeof(buf) - 1;

    vsnprintf(temp, len + 1, format, arg);
    ets_printf(temp);
    if (temp[len - 1] == '\n')
      ets_printf("\r");
  }    
}


void IRAM_ATTR __attribute__((used)) __wrap_phy_printf(const char *format, ... ) {

  int len;
  va_list arg;

  va_start(arg, format);
  phy_printfv(format, arg);
  va_end(arg);

}

void IRAM_ATTR __attribute__((used)) __wrap_wifi_log(int x, int y, int z, const char *format, int a, int b, int c, int d, int e) {

  //va_list arg;
 // va_start(arg, format);
//  ets_printf("WIFI[%d:%d:%d] : \"%p\" ",x,y,z,format);
  //phy_printfv(format, arg);
  //va_end(arg);

  //ets_printf("\r\n");

  //g_log_level = 0x77777777;
  //__real_wifi_log(x,y,z,format,a,b,c,d);
}

#endif
