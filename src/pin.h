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


// -- pin (GPIO) manipulation --
// Pin is the synonym of GPIO throughout the espshell code & docs. There is no support for pin remapping simply because
// I don't have an appropriate board, so Pin==GPIO
//
// Main command here is "pin":
//
// Command "pin" is a tiny command processor itself: one can enter multiple arguments
// to the "pin" command to form a sort of a microcode program which gets executed:
//
// "esp32#>pin 2 high delay 100 low delay 100 loop infinite"

// TODO: join flags together if there are no other commands except pinMode:
// TODO: "pin 2 in out up open" should be converted to single pinForceMode(), not 4


#if COMPILING_ESPSHELL

#define PIN_MAX (NUM_PINS - 1)



// -- GPIO Internal Save Register --
// Structure which is used to save/load pin states by "pin X save"/"pin X load": (throughout docs it is 
// called "pin internal register")
//
// Entries are populated by pin_save() and applied by pin_load(), consequent pin_save overwrites previous save.
// NOTE: Internal register exists only for physical pins. Virtual pins (CONST_1 and CONST_0) are not saved here!
//
static struct {

  uint8_t  flags;    // Saved INPUT,PULLUP,... Arduino pin flags (as per pinMode() )
  bool     value;    // Saved digital value
  uint16_t sig_out;  // Signal connected (GPIO_Matrix mode)
  uint16_t fun_sel;  // Function selector (IO_MUX mode)
  int      bus_type; // PeriMan bus type, we need it to keep data in sync with Arduino Core

} Pins[NUM_PINS];


// Number of available functions in IO_MUX
// Classic ESP32 has 6 functions per pin. Function 0 selects IO_MUX GPIO mode, function 2 selects GPIO_MATRIX GPIO mode
// ESP32P4 has only 4 functions
// All other ESP32 variants have 5 functions with function 1 being GPIO_MATRIX selector
//
#ifdef CONFIG_IDF_TARGET_ESP32
#  define IOMUX_NFUNC 6
#elif defined(CONFIG_IDF_TARGET_ESP32P4)
#  define IOMUX_NFUNC 4
#else
#  define IOMUX_NFUNC 5
#endif

// -- IO_MUX function code --> human readable text mapping --
//
// Each ESP32 variant has its own mapping but I made tables only for ESP32 and ESP32S3/2 simply because I 
// do have these boards
//
// Each pin of ESP32 carries one (out of 5 or 6) function: it can be either a "Simple GPIO" or be a periferial pin:
// e.g. SD_DATA0 or UART_TX etc.
//
// Values like "0", "15" means GPIO function. E.g. "7" means Function="GPIO7"
// Values of zero mean this function is undefined/unused
//
//TODO: add support for other Espressif ESP32 variants (namely C3, C6, C61 and H2)
//
static const char *io_mux_func_name[NUM_PINS][IOMUX_NFUNC] = {

#ifdef CONFIG_IDF_TARGET_ESP32

  { "0", "CLK_OUT1", "0", 0, 0, "EMAC_TX_CLK" },
  { "U0TXD", "CLK_OUT3", "1", 0, 0, "EMAC_RXD2" },
  { "2", "HSPIWP", "2", "HS2_DATA0", "SD_DATA0", 0 },
  { "U0RXD", "CLK_OUT2", "3", 0, 0, 0 },
  { "4", "HSPIHD", "4", "HS2_DATA1", "SD_DATA1", "EMAC_TX_ER" },
  { "5", "VSPICS0", "5", "HS1_DATA6", 0, "EMAC_RX_CLK" },
  { "SD_CLK", "SPICLK", "6", "HS1_CLK", "U1CTS", 0 },
  { "SD_DATA0", "SPIQ", "7", "HS1_DATA0", "U2RTS", 0 },
  { "SD_DATA1", "SPID", "8", "HS1_DATA1", "U2CTS", 0 },
  { "SD_DATA2", "SPIHD", "9", "HS1_DATA2", "U1RXD", 0 },
  { "SD_DATA3", "SPIWP", "10", "HS1_DATA3", "U1TXD", 0 },
  { "SD_CMD", "SPICS0", "11", "HS1_CMD", "U1RTS", 0 },
  { "MTDI", "HSPIQ", "12", "HS2_DATA2", "SD_DATA2", "EMAC_TXD3" },
  { "MTCK", "HSPID", "13", "HS2_DATA3", "SD_DATA3", "EMAC_RX_ER" },
  { "MTMS", "HSPICLK", "14", "HS2_CLK", "SD_CLK", "EMAC_TXD2" },
  { "MTDO", "HSPICS0", "15", "HS2_CMD", "SD_CMD", "EMAC_RXD3" },
  { "16", 0, "16", "HS1_DATA4", "U2RXD", "EMAC_CLK_OUT" },
  { "17", 0, "17", "HS1_DATA5", "U2TXD", "EMAC_CLK_180" },
  { "18", "VSPICLK", "18", "HS1_DATA7", 0, 0 },
  { "19", "VSPIQ", "19", "U0CTS", 0, "EMAC_TXD0" },
  { "20", "20", "20", "20", "20", "20" },
  { "21", "VSPIHD", "21", 0, 0, "EMAC_TX_EN" },
  { "22", "VSPIWP", "22", "U0RTS", 0, "EMAC_TXD1" },
  { "23", "VSPID", "23", "HS1_STROBE", 0, 0 },
  { 0, 0, 0, 0, 0, 0 },
  { "25", 0, "25", 0, 0, "EMAC_RXD0" },
  { "26", 0, "26", 0, 0, "EMAC_RXD1" },
  { "27", 0, "27", 0, 0, "EMAC_RX_DV" },
  { 0, 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0, 0 },
  { "32", 0, "32", 0, 0, 0 },
  { "33", 0, "33", 0, 0, 0 },
  { "34", 0, "34", 0, 0, 0 },
  { "35", 0, "35", 0, 0, 0 },
  { "36", 0, "36", 0, 0, 0 },
  { "37", 0, "37", 0, 0, 0 },
  { "38", 0, "38", 0, 0, 0 },
  { "39", 0, "39", 0, 0, 0 },

#elif defined(CONFIG_IDF_TARGET_ESP32S3)

  // ESP32S3 MUX functions for pins. S3 has only 5 functions per pin 
  { "0", "0", 0, 0, 0 },
  { "1", "1", 0, 0, 0 },
  { "2", "2", 0, 0, 0 },
  { "3", "3", 0, 0, 0 },
  { "4", "4", 0, 0, 0 },
  { "5", "5", 0, 0, 0 },
  { "6", "6", 0, 0, 0 },
  { "7", "7", 0, 0, 0 },
  { "8", "8", 0, "SUBSPICS1", 0 },
  { "9", "9", 0, "SUBSPIHD", "FSPIHD" },
  { "10", "10", "FSPIIO4", "SUBSPICS0", "FSPICS0" },
  { "11", "11", "FSPIIO5", "SUBSPID", "FSPID" },
  { "12", "12", "FSPIIO6", "SUBSPICLK", "FSPICLK" },
  { "13", "13", "FSPIIO7", "SUBSPIQ", "FSPIQ" },
  { "14", "14", "FSPIDQS", "SUBSPIWP", "FSPIWP" },
  { "15", "15", "U0RTS", 0, 0 },
  { "16", "16", "U0CTS", 0, 0 },
  { "17", "17", "U1TXD", 0, 0 },
  { "18", "18", "U1RXD", "CLK_OUT3", 0 },
  { "19", "19", "U1RTS", "CLK_OUT2", 0 },
  { "20", "20", "U1CTS", "CLK_OUT1", 0 },
  { "21", "21", 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { "SPICS1", "26", 0, 0, 0 },
  { "SPIHD", "27", 0, 0, 0 },
  { "SPIWP", "28", 0, 0, 0 },
  { "SPICS0", "29", 0, 0, 0 },
  { "SPICLK", "30", 0, 0, 0 },
  { "SPIQ", "31", 0, 0, 0 },
  { "SPID", "32", 0, 0, 0 },
  { "33", "33", "FSPIHD", "SUBSPIHD", "SPIIO4" },
  { "34", "34", "FSPICS0", "SUBSPICS0", "SPIIO5" },
  { "35", "35", "FSPID", "SUBSPID", "SPIIO6" },
  { "36", "36", "FSPICLK", "SUBSPICLK", "SPIIO7" },
  { "37", "37", "FSPIQ", "SUBSPIQ", "SPIDQS" },
  { "38", "38", "FSPIWP", "SUBSPIWP", 0 },
  { "MTCK", "39", "CLK_OUT3", "SUBSPICS1", 0 },
  { "MTDO", "40", "CLK_OUT2", 0, 0 },
  { "MTDI", "41", "CLK_OUT1", 0, 0 },
  { "MTMS", "42", 0, 0, 0 },
  { "U0TXD", "43", "CLK_OUT1", 0, 0 },
  { "U0RXD", "44", "CLK_OUT2", 0, 0 },
  { "45", "45", 0, 0, 0 },
  { "46", "46", 0, 0, 0 },
  { "SPIC_PDIF", "47", "SSPICPDIF", 0, 0 },
  { "SPIC_NDIF", "48", "SSPICNDIF", 0, 0 },

#elif defined(CONFIG_IDF_TARGET_ESP32S2)

  // ESP32S2 MUX functions for pins
  { "0", "0", 0, 0, 0 },
  { "1", "1", 0, 0, 0 },
  { "2", "2", 0, 0, 0 },
  { "3", "3", 0, 0, 0 },
  { "4", "4", 0, 0, 0 },
  { "5", "5", 0, 0, 0 },
  { "6", "6", 0, 0, 0 },
  { "7", "7", 0, 0, 0 },
  { "8", "8", 0, "SUBSPICS1", 0 },
  { "9", "9", 0, "SUBSPIHD", "FSPIHD" },
  { "10", "10", "FSPIIO4", "SUBSPICS0", "FSPICS0" },
  { "11", "11", "FSPIIO5", "SUBSPID", "FSPID" },
  { "12", "12", "FSPIIO6", "SUBSPICLK", "FSPICLK" },
  { "13", "13", "FSPIIO7", "SUBSPIQ", "FSPIQ", "" },
  { "14", "14", "FSPIDQS", "SUBSPIWP", "FSPIWP" },
  { "XTAL_32K_P", "15", "U0RTS", 0, 0 },
  { "XTAL_32K_N", "16", "U0CTS", 0, 0 },
  { "DAC_1", "17", "U1TXD", 0, 0 },
  { "DAC_2", "18", "U1RXD", "CLK_OUT3", 0 },
  { "19", "19", "U1RTS", "CLK_OUT2", 0 },
  { "20", "20", "U1CTS", "CLK_OUT1", 0 },
  { "21", "21", 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { 0, 0, 0, 0, 0 },
  { "SPICS1", "26", 0, 0, 0 },
  { "SPIHD", "27", 0, 0, 0 },
  { "SPIWP", "28", 0, 0, 0 },
  { "SPICS0", "29", 0, 0, 0 },
  { "SPICLK", "30", 0, 0, 0 },
  { "SPIQ", "31", 0, 0, 0 },
  { "SPID", "32", 0, 0, 0 },
  { "33", "33", "FSPIHD", "SUBSPIHD", "SPIIO4" },
  { "34", "34", "FSPICS0", "SUBSPICS0", "SPIIO5" },
  { "35", "35", "FSPID", "SUBSPID", "SPIIO6" },
  { "36", "36", "FSPICLK", "SUBSPICLK", "SPIIO7" },
  { "37", "37", "FSPIQ", "SUBSPIQ", "SPIDQS" },
  { "38", "38", "FSPIWP", "SUBSPIWP", 0 },
  { "MTCK", "39", "CLK_OUT3", "SUBSPICS1", 0 },
  { "MTDO", "40", "CLK_OUT2", 0, 0 },
  { "MTDI", "41", "CLK_OUT1", 0, 0 },
  { "MTMS", "42", 0, 0, 0 },
  { "U0TXD", "43", "CLK_OUT1", 0, 0 },
  { "U0RXD", "44", "CLK_OUT2", 0, 0 },
  { "45", "45", 0, 0, 0 },
  { "46", "46", 0, 0, 0 },

#elif defined(CONFIG_IDF_TARGET_ESP32P4)

// ESP32P4 MUX functions for pins. P4 has 4 functions per pin 
// Source ESP32P4 TRM, "Table 9.14-1. HP IO MUX Pin Functions"
  { "0", "0", 0, 0 },
  { "1", "1", 0, 0 },

  { "MTCK", "2", 0, 0 },
  { "MTDI", "3", 0, 0 },
  { "MTMS", "4", 0, 0 },
  { "MTDO", "5", 0, 0 },

  { "6", "6", 0, "SPI2_HOLD" },
  { "7", "7", 0, "SPI2_CS" },
  { "8", "8", "UART0_RTS", "SPI2_D" },
  { "9", "9", "UART0_CTS", "SPI2_CK" },
  { "10", "10", "UART1_TXD", "SPI2_Q" },
  { "11", "11", "UART1_RXD", "SPI2_WP" },
  { "12", "12", "UART1_RTS", 0 },
  { "13", "13", "UART1_CTS", 0 },
  { "14", "14", 0, 0 },
  { "15", "15", 0, 0 },
  { "16", "16", 0, 0 },
  { "17", "17", 0, 0 },
  { "18", "18", 0, 0 },
  { "19", "19", 0, 0 },
  { "20", "20", 0, 0 },
  { "21", "21", 0, 0 },
  { "22", "22", 0, 0 },
  { "23", "23", 0, "REF_50M_CK" },
  { "24", "24", 0, 0 },
  { "25", "25", 0, 0 },
  { "26", "26", 0, 0 },
  { "27", "27", 0, 0 },
  { "28", "28", "SPI2_CS", "ETH_RXDV" },
  { "29", "29", "SPI2_D", "ETH_RXD0" },
  { "30", "30", "SPI2_CK", "ETH_RXD1" },
  { "31", "31", "SPI2_Q", "ETH_RXER" },
  { "32", "32", "SPI2_HOLD", "RMII_CLK" },
  { "33", "33", "SPI2_WP", "ETH_TX_EN" },
  { "34", "34", "SPI2_IO4", "ETH_TXD0" },
  { "35", "35", "SPI2_IO5", "ETH_TXD1" },
  { "36", "36", "SPI2_IO6", "ETH_TXER" },
  { "UART0_TX", "37", "SPI2_IO7", 0 },
  { "UART0_RX", "38", "SPI2_DQS", 0 },
  { "SD1_CDATA0", "39", 0, "REF_50M_CK" },
  { "SD1_CDATA1", "40", 0, "ETH_TX_EN" },
  { "SD1_CDATA2", "41", 0, "ETH_TXD0" },
  { "SD1_CDATA3", "42", 0, "ETH_TXD1" },
  { "SD1_CCLK", "43", 0, "ETH_TXER" },
  { "SD1_CCMD", "44", 0, "RMII_CLK" },
  { "SD1_CDATA4", "45", 0, "ETH_RXDV" },
  { "SD1_CDATA5", "46", 0, "ETH_RXD0" },
  { "SD1_CDATA6", "47", 0, "ETH_RXD1" },
  { "SD1_CDATA7", "48", 0, "ETH_RXER" },
  { "49", "49", 0, "ETH_TX_EN" },
  { "50", "50", 0, "RMII_CLK" },
  { "51", "51", 0, "ETH_RXDV" },
  { "52", "52", 0, "ETH_RXD0" },
  { "53", "53", 0, "ETH_RXD1" },
  { "54", "54", 0, "ETH_RXER" },
#else
#  warning "Unsupported target, using dummy IO_MUX function name table"
#  warning "Command [show iomux] will not be functional :("
  0 // all zeros
#endif  // CONFIG_IDF_TARGET...
}; //iomux function table

// -- Forwards --
static void pin_save(int pin);


// -- Startup: RESERVED pins number prefetch --
//
// Since RESERVED pins logic is broken on this version of ESP-IDF (since 3.2.0) we want to precache 
// reserved pin numbers on startup: there will be FLASH SPI pins but not UART0 - as UART gets initialized later.
//
// These are truly **reserved** pins: accessing them will likely crash your system. Pins, which were "reserved" later
// by drivers are NOT considered **reserved**
//
static uint64_t Reserved = 0;

static void __attribute__((constructor)) _pin_cache_gpios() {

  for (unsigned char p = 0; p < NUM_PINS; p++) 
    if (pin_exist_silent(p)) {
      unsigned char reserved = esp_gpio_is_pin_reserved(p) & 1;
      // TODO: this is a hack
#if CONFIG_IDF_TARGET_ESP32
      if (p > 33)
        reserved = 0;
#endif
      // On ESP32S3 with PSRAM pins 33..37 are usually used to access OPI PSRAM        
      // However, at the time of pin_cache_gpios() these pins are not yet allocated, so we mark them manually.
      // It works in most but not all cases. Anyway it is all JFYI only: you can use reserved pins as you wish
      // TODO: add other targets
#if CONFIG_IDF_TARGET_ESP32S3
      if (p > 32 && p < 38)
        reserved = 1;
#endif
      if (reserved)
        Reserved |= 1ULL << p;

      // Save GPIO state so first "pin X load" will load valid data, not all-zeros
      pin_save(p);
    }
}


//
static bool inline __attribute__((const)) pin_isreal(unsigned int const pin) {
  return pin != GPIO_MATRIX_CONST_ZERO_INPUT && pin != GPIO_MATRIX_CONST_ONE_INPUT;
}
//
static bool inline __attribute__((const)) pin_isvirtual(unsigned int const pin) {
  return pin == GPIO_MATRIX_CONST_ZERO_INPUT || pin == GPIO_MATRIX_CONST_ONE_INPUT;
}

// Check if pin is reserved. By reserved we mean a GPIO which is critically important for normal SoC function:
// these are SPI lines connecting CPU to FLASH and PSRAM
// 
static bool pin_is_reserved(unsigned char pin) {
  
  return Reserved & (1ULL << pin);
}

#if ESP_IDF_VERSION_MAJOR < 5
#  error "ESP-IDF version 5.x.x or higher is required: update your Arduino Core"
#endif

#if ESP_IDF_VERSION_MAJOR > 5
#  define gpio_pad_select_gpio rom_gpio_pad_select_gpio
#  define gpio_matrix_in rom_gpio_matrix_in
#  define gpio_matrix_out rom_gpio_matrix_out
#endif

// Read GPIO configuration: pull up/down, input enable/disable etc.
// Previously it was a call to gpio_ll_get_io_config( ... ) a function with many arguments, but
// ESP-IDF 5.5 has breaking change (changed arguments of gpio_ll_get_io_config() to a single struct).
//
// NOTE: Pin must be physical pin, this must be checked before calling this function
// 
static void pin_get_io_config(uint8_t pin,
                              bool *pu,          // pull up? 
                              bool *pd,          // pull down?
                              bool *ie,          // input enable?
                              bool *oe,          // output enable?
                              bool *od,          // open drain?
                              uint32_t *drv,     // drive streinght
                              uint32_t *fun_sel, // iomux function
                              uint32_t *sig_out, // output peri signal
                              bool *slp_sel) {

#if (ESP_IDF_VERSION_MAJOR == 5) && (ESP_IDF_VERSION_MINOR < 5)
  gpio_ll_get_io_config(&GPIO, pin, pu, pd, ie, oe, od, drv, fun_sel, sig_out, slp_sel);
#else
#  define X(_Member) *_Member = c._Member
  gpio_io_config_t c;
  gpio_get_io_config((gpio_num_t)pin, &c);
  X(fun_sel);  X(sig_out);  X(drv);  X(pu);  X(pd);  X(ie);  X(oe);  X(od);  X(slp_sel);
#  undef X
#endif // Old or new IDF?
}


// WARNING! Not reentrat, use with caution
// WARNING! Undefined behaviour IF io_mux_func_name[][] is a long number, as a text: "12345". These numbers
//          are pin numbers and are not expected to go beyound 255
static const char *iomux_funame(unsigned char pin, unsigned char func) {
  static char gpio[8] = {'G','P','I','O',0}; 
  
  if (pin_isvirtual(pin))
    return "CONST";

  return  func < IOMUX_NFUNC && 
          pin < NUM_PINS && 
          io_mux_func_name[pin][func] ? ( io_mux_func_name[pin][func][0] >= '0' && 
                                          io_mux_func_name[pin][func][0] <= '9' ? (strcpy(&gpio[4], io_mux_func_name[pin][func]), gpio) 
                                                                                : io_mux_func_name[pin][func])
                                      : " -undef- ";
}

// Display iomux table: all pins and every function available for every pin.
// Function which is currently selected for the pin is displayed in reverse colors plus "*" symbol is
// displayed after function name
//

static int cmd_show_iomux(UNUSED int argc, UNUSED char **argv) {
  unsigned int pin,i;

  bool pd, pu, ie, oe, od, slp_sel;
  uint32_t drv, fun_sel, sig_out;
  uint8_t start_pin = 0, stop_pin = PIN_MAX;

  // helper function which prints header and a line. depending on the argument
  // it prints either header then line or line then header
  //
  void draw_header() {

    q_print("%<r>🔌Pin");
    for (i = 0; i < IOMUX_NFUNC; i++)
       q_printf("│ Function %d ",i);
    q_print("</>\r\n");
  }

  void draw_hline() {
    q_print("%─────");
    for (i = 0; i < IOMUX_NFUNC; i++)
      q_print("┼────────────");
    q_print("</>\r\n");
  }

  // Read optional "start from" pin number
  if (argc > 2)
    start_pin = q_atol(argv[2], start_pin);

  // Read optional "finish by" pin number
  if (argc > 3)
    stop_pin = q_atol(argv[3], stop_pin);
  if (stop_pin > PIN_MAX)
    stop_pin = PIN_MAX;

  if (start_pin != 0 || stop_pin != PIN_MAX) 
    HELP(q_printf( "%% NOTE: Displaying only pins <i>%u..%u</>. Use \"<i>show iomux</>\" to display all\r\n",start_pin,stop_pin));
  HELP(q_print( "% IO MUX has <i>" xstr(IOMUX_NFUNC) "</> functions for every pin. The mapping is as follows:\r\n"));

  
  draw_header();
  draw_hline();

  // run through all the pins
  for (pin = start_pin; pin <= stop_pin; pin++) {
    
    if (pin_exist_silent(pin)) {

      char color = 'n';
      const char *mark = " ";

      if (pin_is_input_only_pin(pin)) {
        color = 'g';
        mark = "➜";
      } else if (pin_is_reserved(pin)) { // reserved at startup (flash/psram)
        mark = "✖";
        color = 'w';
      }
#if 0      
       else if (esp_gpio_is_pin_reserved(pin)) { // reserved recently (uart/spi/etc)
        mark = 'x';
        color = 'i';
      }
#endif      
      q_printf( "%% %s<%c>%02u</> ",mark,color,pin);

      // get pin IO_MUX function currently selected
      // TODO: just read IOMUX register.

      pin_get_io_config(pin, &pu, &pd, &ie, &oe, &od, &drv, &fun_sel, &sig_out, &slp_sel);

      // For each pin, run through all its functions. 
      // Highligh function that is currently assigned to the pin (via pre/post tags)
      for (int i = 0; i < IOMUX_NFUNC; i++) {
        const char *pre = (i == fun_sel) ? "<r>" : "";    // gcc must fold two comparisions into one
        const char *post = (i == fun_sel) ? "✅</>" : "  ";
        
        q_printf("│%s %-9.9s%s", pre, iomux_funame(pin, i), post);
        
      }
      q_print(CRLF);
    }
  }

  draw_hline();
  draw_header();

  HELP(q_print( "\r\n"
                "% <u>Legend</>:\r\n"
                "%   Function, that is currently assigned to the pin is <r>marked with \"✅\"</>\r\n"
                "%   Input-only pins (marked \"➜\") are <g>green</> (ESP32 only)\r\n"
                "%   Pins that are <w>reserved</> are labelled with \"<b>✖</>\", avoid them!\r\n"));
  return 0;
}


// Virtual IO_MUX function #255, which has nothing to do with IO_MUX. Instead it calls gpio_pad_select_gpio()
#define PIN_FUNC_PAD_SELECT_GPIO (unsigned char)(-1) 

// Set IO_MUX / GPIO Matrix function for the pin
// /pin/       - pin number
// /function/  - IO_MUX function code (in range [0..IOMUX_NFUNC) ). Code 0 is usually "GPIO via IO_MUX"
//               while function #1 is the "GPIO via GPIO_Matrix" (with one exception: original ESP32 uses function#2
//               for that); can be PIN_FUNC_PAD_SELECT_GPIO
//               
static bool pin_set_iomux_function(unsigned char pin, unsigned char function) {

  if (pin_isvirtual(pin))
    return false;

  // Special case for a non-existent function 0xff: reset pin, execute IDF's gpio_pad_select_gpio and return
  // TODO: to be removed
  if (function == PIN_FUNC_PAD_SELECT_GPIO) {
    gpio_reset_pin(pin);
    gpio_pad_select_gpio(pin);
    return true;
  }
  
  // Sanity check for arguments
  if (function >= IOMUX_NFUNC) {
    HELP(q_printf("%% <e>Invalid function number! Good ones are these: 0..%d</>\r\n",IOMUX_NFUNC - 1));
    return false;
  }

  // Set new IO_MUX function for the pin
  gpio_ll_func_sel(&GPIO, pin, function);
  return true;
}


// Same as digitalRead() but reads all pins no matter what.
// Public API. It is much faster than digitalRead()
//
int digitalForceRead(int pin) {

  if (pin == GPIO_MATRIX_CONST_ONE_INPUT)
    return HIGH;
  if (pin == GPIO_MATRIX_CONST_ZERO_INPUT)
    return LOW;
  gpio_ll_input_enable(&GPIO, pin);
  return gpio_ll_get_level(&GPIO, pin) ? HIGH : LOW;
}

// same as digitalWrite() but bypasses periman so no init/deinit
// callbacks are called. pin bus type remain unchanged
//
void digitalForceWrite(int pin, unsigned char level) {
  if (likely(pin_isreal(pin))) {
    gpio_ll_output_enable(&GPIO, pin);
    gpio_set_level((gpio_num_t)pin, level == HIGH ? 1 : 0);
  }
}

// ESP32 Arduino Core as of version 3.0.5 (at the moment of writing) defines pin OUTPUT flag as both INPUT and OUTPUT
// "_ONLY" here a bit misleading here: pin can be INPUT and OUTPUT_ONLY at the same time.
#ifndef OUTPUT_ONLY
#define OUTPUT_ONLY ((OUTPUT) & ~(INPUT))
#endif

// same as pinMode() but calls IDF directly, bypassing
// PeriMan's pin deinit/init. As a result it allows flags manipulation on
// reserved pins without crashing & rebooting
//
// exported (non-static) to allow use in a sketch (by including "extra/espshell.h" in
// user sketch .ino file)
//
void pinForceMode(unsigned int pin, unsigned int flags) {

  // Set Arduino flags to the pin using ESP-IDF functions
  // NOTE: do not replace "(flags & MACRO) == MACRO" with "flags & MACRO": Arduino flags can have more than
  //       1 bit set

  if (pin_isvirtual(pin))
    return ;

  if ((flags & PULLUP) == PULLUP)         gpio_ll_pullup_en(&GPIO, pin);    else gpio_ll_pullup_dis(&GPIO, pin);
  if ((flags & PULLDOWN) == PULLDOWN)     gpio_ll_pulldown_en(&GPIO, pin);  else gpio_ll_pulldown_dis(&GPIO, pin);
  if ((flags & OPEN_DRAIN) == OPEN_DRAIN) gpio_ll_od_enable(&GPIO, pin);    else gpio_ll_od_disable(&GPIO, pin);
  if ((flags & INPUT) == INPUT)           gpio_ll_input_enable(&GPIO,pin); else gpio_ll_input_disable(&GPIO,pin);

  // OUTPUT_ONLY is a "true" OUTPUT flag (see macro definition above)
  // workaround for Arduino Core's workaround :)

  if ((flags & OUTPUT_ONLY) != OUTPUT_ONLY)
    gpio_ll_output_disable(&GPIO,pin); 
  else
    if (!pin_is_input_only_pin(pin)) 
      gpio_ll_output_enable(&GPIO,pin);
}


// When user attempts to use non-existent pin (i.e. a pin number which is out of range or 
// a pin number which does not exist by design) then this notice is displayed
// TODO: should we precache these q_printf() output at startup?
//
static bool pin_not_exist_notice(unsigned char pin) {
#if WITH_HELP
  
  // dump pin numbers. if /invert/==0 then RESERVED pins are displayed, if /invert/ == 1
  // then UNUSED pins are displayed
  void list_pins(unsigned char invert) {
    unsigned char p, res = 0;
    for (p = 0; p < NUM_PINS; p++) {
        if (pin_exist_silent(p) && (pin_is_reserved(p) ^ invert)) {
          q_printf("%u ", p);
          res++;
        }
    }
    if (!res)
      q_print("none</>");
    else
      q_printf("(%u pins)</>", res);
  }

  
  if (pin >= NUM_PINS)
    q_printf("%% Valid pin numbers are from <i>0</> to <i>%u</>, please note that\r\n%% ", PIN_MAX);
#if defined(CONFIG_IDF_TARGET_ESP32P4)
  // ESP32P4 has all its pins available to the user, there is no gap in pin numbers
#else
  // Older ESP32 models all have gaps in  their GPIO numbers
  else
    q_print("% Unfortunately ");
  q_printf("following pins do not exist: <i>  ");
  
  for (pin = 0; pin < NUM_PINS; pin++)
    if ((SOC_GPIO_VALID_GPIO_MASK & ((uint64_t)1 << pin)) == 0)
      q_printf("%u  ", pin);
#endif // SoC with non-existent pins  

  // Dump RESERVED pins.
  q_print("</>\r\n"
          "% Reserved (SPI FLASH, SPI RAM): <i> ");
  list_pins(0);
  q_print("</>\r\n% Available: <g>");
  list_pins(1);
  q_print("</>\r\n");

  q_printf("%% Pins %u and %u are \"virtual\": sources of constant 1/0\r\n",GPIO_MATRIX_CONST_ONE_INPUT,GPIO_MATRIX_CONST_ZERO_INPUT);
 // TODO: display the list of RTC_GPIO pins. These are used in particular in nap alarm command when setting wakeup GPIO numbers: only RTC_GPIOs can be used for that
#if CONFIG_IDF_TARGET_ESP32
  q_printf("%% Pins <g>34..39</> can be only used as INPUT!\r\n");
#endif      

#endif  // WITH_HELP

  return false;
}

// pin number is in range and is a valid GPIO number?
static inline bool pin_exist_silent(unsigned int pin) {
  return  pin == GPIO_MATRIX_CONST_ONE_INPUT || 
          pin == GPIO_MATRIX_CONST_ZERO_INPUT ||
        ((pin < NUM_PINS) && (((uint64_t)1 << pin) & SOC_GPIO_VALID_GPIO_MASK));
}


static inline bool pin_exist(unsigned int pin) {
  return pin_exist_silent(pin) ? true
                               : pin_not_exist_notice(pin);
}


// Check if pin can be used as a wakeup sorce in command "nap alarm"
static bool pin_can_wakeup(uint8_t pin) {

  uint8_t printed = 0;

  if (pin_exist(pin) &&
      pin_isreal(pin) && // pilestain
      esp_sleep_is_valid_wakeup_gpio(pin))
    return true;

  q_printf("%% GPIO#%u is not capable of \"CPU wake up\"\r\n"
           "%% Following GPIOs can be used to wake up CPU from sleep:\r\n"
           "%%", pin);

  for (int i = 0; i < NUM_PINS; i++)
    if (pin_exist_silent(i)) 
      if (esp_sleep_is_valid_wakeup_gpio(i)) {
        q_printf(" %u",i);
        // insert crlf after every 16 pins
        if (!((++printed)%16))
          q_print("\r\n%%");
      }
    
  
  q_printf(" (%d pins)\r\n",printed);
  return false;
}

// save pin to internal register
//
static void pin_save(int pin) {

  bool pd, pu, ie, oe, od, slp_sel;
  uint32_t drv, fun_sel, sig_out;

  if (pin_isreal(pin)) {

    pin_get_io_config(pin, &pu, &pd, &ie, &oe, &od, &drv, &fun_sel, &sig_out, &slp_sel);

    //Pin peri connections:
    // If fun_sel == PIN_FUNC_GPIO then sig_out is the signal ID
    // to route to the pin via GPIO Matrix.

    Pins[pin].sig_out = sig_out;
    Pins[pin].fun_sel = fun_sel;
    Pins[pin].bus_type = perimanGetPinBusType(pin);

    //save digital value for OUTPUT GPIO
    if (Pins[pin].bus_type == ESP32_BUS_TYPE_GPIO && oe)
      Pins[pin].value = (digitalForceRead(pin) == HIGH);

    Pins[pin].flags = 0;
    if (pu) Pins[pin].flags |= PULLUP;
    if (pd) Pins[pin].flags |= PULLDOWN;
    if (ie) Pins[pin].flags |= INPUT;
    if (oe) Pins[pin].flags |= OUTPUT_ONLY;
    if (od) Pins[pin].flags |= OPEN_DRAIN;
  }
}  

// Reset & set to GPIO_Matrix 
// Invokes PeriMan to be in sync with ArduinoCore
//
static void pin_reset(int pin) {
    pinMode(pin, 0); // Trigger Arduino Core to call deinit() and release GPIO
    gpio_reset_pin(pin);
    pin_set_iomux_function(pin, PIN_FUNC_GPIO);
}
// Load pin state from Pins[] array
// Attempt is made to restore GPIO Matrix connections however it is not working as intended
//
static void pin_load(int pin) {

  if (pin_isreal(pin)) {

    // 1. restore pin mode
    pinForceMode(pin, Pins[pin].flags);

    //2. attempt to restore peripherial connections:
    //   If pin was not configured or was simple GPIO function then restore it to simple GPIO
    //   If pin had a connection through GPIO Matrix, restore IN & OUT signals connection
    if (Pins[pin].fun_sel != PIN_FUNC_GPIO) {
      pin_set_iomux_function(pin,Pins[pin].fun_sel);
    } else {
      if (Pins[pin].bus_type == ESP32_BUS_TYPE_INIT || Pins[pin].bus_type == ESP32_BUS_TYPE_GPIO) {
        gpio_pad_select_gpio(pin);

        // restore digital value
        if ((Pins[pin].flags & OUTPUT_ONLY) && (Pins[pin].bus_type == ESP32_BUS_TYPE_GPIO))
          digitalForceWrite(pin, Pins[pin].value ? HIGH : LOW);
      } else {
        // unfortunately this will not work with Arduino :(
        // Once lost, matrix connections can not be properly restored because of Periman's deinit, which uninstall drivers
#if 0      
        if (Pins[pin].flags & OUTPUT_ONLY)
          gpio_matrix_out(pin, Pins[pin].sig_out, false, false);
        if (Pins[pin].flags & INPUT)
          gpio_matrix_in(pin, Pins[pin].sig_out, false);
#endif        
      }
    }
  }
}

// Input-Only pins as per Tech Ref. Seems like only original
// ESP32 has these while newer models have all GPIO capable
// of Input & Output
//
static inline bool pin_is_input_only_pin(int pin) {
  return !GPIO_IS_VALID_OUTPUT_GPIO(pin);
}


// strapping pins as per Technical Reference (a 64bit bitmask)
//
#ifdef CONFIG_IDF_TARGET_ESP32
#  define STRAPPING_PINS ((1 | (1 << 2) | (1 << 5) | (1 << 12) | (1 << 15)))
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
#  define STRAPPING_PINS ((1ULL | (1ULL << 45) | (1ULL << 46)))
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
#  define STRAPPING_PINS ((1ULL | (1ULL << 3) | (1ULL << 45) | (1ULL << 46)))
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
#  define STRAPPING_PINS ((1 << 2) | (1 << 8) | (1 << 9))
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
#  define STRAPPING_PINS ((1 << 8) | (1 << 9) | (1 << 12) | (1 << 14) | (1 << 15))
#elif defined(CONFIG_IDF_TARGET_ESP32H2)
#  define STRAPPING_PINS ((1 << 8) | (1 << 9) | (1 << 25))
#elif defined(CONFIG_IDF_TARGET_ESP32P4)
#  define STRAPPING_PINS ((1ULL << 34) | (1ULL << 35) | (1ULL << 36) | (1ULL << 37) | (1ULL << 38))
#else
#  define STRAPPING_PINS 0
// TODO: Add H4, C5, C61 and S31
#  warning "Unsupported (yet) target, pin_is_strapping_pin() is disabled. Dont hesitate to add support by yourself!"
#endif

// Check if pin is a strapping pin
static inline bool pin_is_strapping_pin(int pin) {
  return ((unsigned long long)( STRAPPING_PINS ) & ((unsigned long long)1 << pin)) != 0;
}

// BOOT pin. Tied to the ground switched ESP32 to UART download mode
//
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S2 || CONFIG_IDF_TARGET_ESP32S3
#  define BOOT_EN_PIN 0
#elif CONFIG_IDF_TARGET_ESP32C2 || CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C6 || CONFIG_IDF_TARGET_ESP32C61 || CONFIG_IDF_TARGET_ESP32H2
#  define BOOT_EN_PIN 9
#elif CONFIG_IDF_TARGET_ESP32P4
#  define BOOT_EN_PIN 35
#elif CONFIG_IDF_TARGET_ESP32C5
#  define BOOT_EN_PIN 28
#else
#  define BOOT_EN_PIN -1
#  warning "Unsupported (yet) target, pin_is_boot_pin() is disabled. Dont hesitate to add support by yourself!"
#endif

// Check if pin is a BOOT pin
//
static inline bool pin_is_boot_pin(int pin) {
  return pin < 0 ? false : pin == BOOT_EN_PIN;
}




// "pin X"
// "show pin X Y Z ..."
//
// Display pin information: function, direction, mode, pullup/pulldown etc
//
static int cmd_show_pin(int argc, char **argv) {

  unsigned int pin, informed = 0, i;

  if (argc < 2)
    return CMD_MISSING_ARG;

  // depending on the command ("pin X" or "show pin X") we start either from arg1 or arg2
  // /i/ points to pin numbers
  //
  // Process "show pin strapping" command here also
  //
  if (!q_strcmp(argv[0],"pin"))
    i = 1;                                   
  else if (!q_strcmp(argv[0],"show")) {
    if (argc < 3)
      return CMD_MISSING_ARG; //"show pin" with no args

    // show pin strapping?
    if (!q_strcmp(argv[2], "strapping")) {

      uint64_t bits = STRAPPING_PINS;

      if (!bits)
        q_print("% None\n");
      else {
        q_print("% Strapping pins are: ");
        while (bits) {
          int bit = __builtin_ctzll(bits);
          q_printf("%d", bit);
          bits &= bits - 1;
          if (bits)
            q_print(", ");
          else
            q_print("\r\n");
        }
      }

      return 0;
    }

    // show pin NUMBER NUMBER ... NUMBER
    i = 2;

  } else {
    // Handler invoked from somewhere else?
    MUST_NOT_HAPPEN( true );
  }

  // If there more than one argument (i.e. this handler is invoked by "show pin PIN1 PIN2 ... PINn")
  // then we run through all of them 
  while (i < argc) {

    if (pin_exist((pin = q_atol(argv[i], 99)))) {

      bool pu, pd, ie, oe, od, sleep_sel, res;
      uint32_t drv, fun_sel, sig_out;
      peripheral_bus_type_t type;

      // Check for special pin numbers.
      // Virtual GPIO
      if (pin_isvirtual(pin)) 
        q_printf("%% GPIO%u is <u><b>virtual pin</>, source of constant \"%d\"\r\n"
                "%% Can be used in \"pin %u matrix ...\" command\r\n",
                pin, 
                pin == GPIO_MATRIX_CONST_ONE_INPUT, 
                pin);
      else {
      // Normal GPIO
        res = pin_is_reserved(pin);
        q_printf("%% GPIO%u is %s", pin, res ? "reserved for SoC" : "available");

        if (pin_is_strapping_pin(pin))
          q_print(", <i>strapping pin</>");

        if (pin_is_boot_pin(pin))
          q_print(", <i>BOOT pin</>");

        if (pin_is_input_only_pin(pin))
          q_print(", <i>input-only</>");

        const char *usage = "\r\n";
        if ((type = perimanGetPinBusType(pin)) != ESP32_BUS_TYPE_INIT) {
          if (type == ESP32_BUS_TYPE_GPIO)
            usage = ", configured as <i>GPIO</>\r\n";
          else
            usage = ", configured as <i>%s</>\r\n";
        }

        q_printf(usage, perimanGetTypeName(type));
        
        pin_get_io_config(pin, &pu, &pd, &ie, &oe, &od, &drv, &fun_sel, &sig_out, &sleep_sel);

        if (ie || oe || od || pu || pd || sleep_sel) {
          q_print("% Mode:<i> ");

          if (ie) q_print("INPUT, ");
          if (oe) q_print("OUTPUT, ");
          if (pu) q_print("PULL_UP, ");
          if (pd) q_print("PULL_DOWN, ");
          if (od) q_print("OPEN_DRAIN, ");
          if (sleep_sel) q_print("sleep mode selected,");
          if (!pu && !pd && ie) q_print(" input is floating");

          q_print("</>\r\n");

          // Output
          if (oe) {
            q_print("% Output is done via <b>");

            //IO_MUX function == PIN_FUNC_GPIO? It is GPIO matrix then
            if (fun_sel == PIN_FUNC_GPIO) {
              q_print("GPIO Matrix</>, ");
              if (sig_out == SIG_GPIO_OUT_IDX)
                q_print("acts as a simple GPIO output\r\n");
              else
                q_printf("provides path for signal ID: %lu\r\n", sig_out);
            } else
              q_printf("IO MUX</>, (function: <i>%s</>)\r\n", iomux_funame(pin,fun_sel));
          } else
            q_print("% Output is disabled\r\n");

          // Input
          if (ie) {
            q_print("% Input is done via <b>");
            // if pin function is set to GPIO_Matrix, fetch and display all the peri ID's that are connected to this pin
            if (fun_sel == PIN_FUNC_GPIO) {
              q_print("GPIO Matrix</>, ");
              for (int i = 0; i < SIG_GPIO_OUT_IDX; i++)
                if (gpio_ll_get_in_signal_connected_io(&GPIO, i) == pin) {
                  if (!informed)
                    q_print("connected signal IDs: ");
                  informed++;
                  q_printf("%d, ", i);
                }
              if (!informed)
                q_print("acts as a simple GPIO input");
              q_print(CRLF);
            } else
              q_printf("IO MUX</>, (function: <i>%s</>)\r\n", iomux_funame(pin,fun_sel));
          } else
            q_print("% Input is disabled\r\n");
        }    
    // ESP32S3 has its pin 18 and 17 drive capability of 3 but the meaning is 2 and vice-versa
    // WARNING: Official docs have a typo there: they mention GPIO18 and GPIO19 while actual IDF code
    //          says GPIO17 and GPIO18.
    // TODO:Other versions probably have the same behaviour on some other pins. Check TechRefs
    
  #ifdef CONFIG_IDF_TARGET_ESP32S3
        if (pin == 18 || pin == 17) {
          if (drv == 2)
            drv = 3;
          else if (drv == 3) 
            drv = 2;
        }
  #endif
        const unsigned char ma = 5 * (1 << drv); // milliampers (5, 10, 20 or 40 mA)
        q_printf("%% Maximum drive current is <%c>%u</> mA\r\n", ma != 20 ? 'i' : 'b', ma);
    

        // enable INPUT if was not enabled before
        //
        // As of Arduino Core 3.0.5 digitalRead() does not work following cases:
        // 1. pin is interface pin (uart_tx as example),
        // 2. pin is not configured through PeriMan as "simple GPIO"
        // thats why IDF functions are used instead of digitalRead() and pinMode()
        if (!ie)
          gpio_ll_input_enable(&GPIO,pin);
        int val = gpio_get_level(pin);
        if (!ie)
          gpio_ll_input_disable(&GPIO,pin);

        q_printf("%% Digital pin value is <i>%s</>\r\n", val ? "HIGH (1)" : "LOW (0)");
      } // if pin is virtual
    } // if pin exist
    i++;
    q_print("%\r\n");
  } // while (i < argc)
  return 0;
}

// -- Mutant command handlers --
// These are never called by a command processor. Instead, they are called from cmd_pin() handler and their purpose 
// is to offload the cmd_pin() which became too big to read/debug and too heavy for the CPU cache so it was split into 
// smaller handlers. These handlers accept two or three extra parameters as compared to "normal" handlers.
//
// Current argument index is advanced by these micro-handlers so main cmd_pin() can process all arguments 
//


// handles "pin X pwm FREQ DUTY"
// Since pin is multiple-argument command we also pass the /start/ index into argv[] array
// 
static int cmd_pin_pwm(int argc, char **argv,unsigned int pin, unsigned int *start) {

  unsigned int i = *start;
  unsigned int freq;
  float duty;
  // make sure that there are 2 extra arguments after "pwm" keyword
  if ((i + 2) >= argc) {
    HELP(q_print("% <e>Frequency and duty cycle: both are expected</>\r\n"));
    return CMD_MISSING_ARG;
  }
  i++;
  freq = q_atol(argv[i++], PWM_MAX_FREQUENCY + 1);
  *start = i;

  // frequency must be an integer number and duty must be a float point number
  if (freq > PWM_MAX_FREQUENCY) {
    HELP(q_print("% <e>Maximum frequency is " xstr(PWM_MAX_FREQUENCY) " Hz</>\r\n"));
    return i - 1;
  }

  duty = q_atof(argv[i], -1.0f);
  if ( duty < 0.0f || duty > 1.0f ) {
    HELP(q_print("% <e>Duty cycle is a number in range [0..1] (0.01 means 1% duty)</>\r\n"));
    return i;
  }

  // enable/disable tone on given pin. if freq is 0 then tone is
  // disabled
  if (pwm_enable(pin, freq, duty) < 0) {
    HELP(q_print(Failed));
    return CMD_FAILED;
  }

  return 0;
}

// handles "sequence SEQ" keyword
//
static int cmd_pin_sequence(int argc, char **argv,unsigned int pin, unsigned int *start) {

  unsigned int i = *start;
  int seq, j;

  // do we have at least 1 extra arg after ith?
  if ((i + 1) >= argc) {
    HELP(q_printf("%% <e>Sequence number expected after \"%s\"</>\r\n", argv[i]));
    return CMD_MISSING_ARG;
  }
  *start = ++i;

  // Enable selected RMT sequence 'seq' on pin 'pin'
  if (seq_isready((seq = q_atol(argv[i], DEF_BAD)))) {
    //HELP(q_printf("%% Sending sequence %u over GPIO %u\r\n", seq, pin));
    if ((j = seq_send(pin, seq)) == 0)
      return 0;
    q_printf("%% <e>RMT failed with code %d</>\r\n", j);
  } else
    q_printf("%% <e>Sequence %u is not configured</>\r\n", seq);
  return CMD_FAILED;
}

// handles "pin X matrix [in|out SIGNAL_ID]"
// Since pin is multiple-argument command we also pass  /start/ index into argv[] array
// 
static int cmd_pin_matrix(int argc, char **argv,unsigned int pin, unsigned int *start) {

  unsigned int i = *start;

  // set pin function to "Simple GPIO via GPIO Matrix"
  pin_set_iomux_function(pin, PIN_FUNC_GPIO);

  // Is there any signal IDs provided? 
  if (i + 2 < argc) {

    // must be a number or a keyword "gpio"
    if (q_strcmp(argv[i + 2],"gpio") && !isnum(argv[i + 2]))
      return i + 2;

    // read the signal id. defaults to "simple GPIO" on fail
    unsigned int sig_id = q_atol(argv[i + 2],SIG_GPIO_OUT_IDX);
    // TODO: handle "invert" flag/keyword
    if (argv[i + 1][0] == 'i')                     // was it "in" signal?
      gpio_matrix_in(pin, sig_id, false);
    else
      gpio_matrix_out(pin, sig_id, false, false);  // ..no. then it is "out"

    // advance to next keyword (skip [in|out] and SIGNAL_ID)
    *start += 2;
  } else {
    // Disconnect IN signal by reconnecting them to a special pin (Const0)
    // Run through all signals, checking if they are connected to the pin. If they are, reconnect them
    for (i = 0; i < SIG_GPIO_OUT_IDX; i++)
      if (gpio_ll_get_in_signal_connected_io(&GPIO, i) == pin)
        gpio_matrix_in(GPIO_MATRIX_CONST_ZERO_INPUT, i, false);
    
    // Disconnect OUT signal, by attaching new "Simple GPIO Output" signal
    gpio_matrix_out(pin, SIG_GPIO_OUT_IDX, false, false);
  }
 
  return 0;
}

// handles "pin X ... loop COUNT"
// Since pin is multiple-argument command we also pass the /start/ index into argv[] array
// TODO: make COUNT arg to "loop" optional. Omitted count means "loop forever"
//
static int cmd_pin_loop(int argc, char **argv,unsigned int pin, unsigned int *start, unsigned int *count) {

  unsigned int i = *start;
  
  // do we have anything after "loop" ?
  if ((i + 1) >= argc) {
    HELP(q_print("% <e>Loop count (or \"infinite\") is expected after \"loop\"</>\r\n"));
    return CMD_MISSING_ARG;
  }
  
  *start = ++i;

  // loop must be the last keyword, so we can strip it later
  if ((i + 1) < argc) {
    HELP(q_print("% <e>\"loop\" must be the last keyword</>\r\n"));
    return i + 1;
  }
  // read loop count.
  // if loop count is not a number (e.g. it is a keyword "infinite") then loop count is set to 0, which means "infinity"
  *count = q_atol(argv[i], 0);

  // TODO: should we remove this? Printing creates a huge delay on a first pass. We can detect the loop before starting
  //       processing and show hint at that time. This delay can affect delay-sensetive "pin" commands
  
  if (*count)
    HELP(q_printf("%% Repeating whole command %u more times%s\r\n", *count - 1,is_foreground_task() ? ", press <Enter> to abort" : ""));
  else
    HELP(q_printf("%% Repeating whole command infinitely%s\r\n", is_foreground_task() ? ", press <Enter> to abort" : ""));

  return 0;
}


// "pin NUM arg1 arg2 .. argn"
//
// Big fat "pin" command. Processes multiple arguments
// TODO: Caching of arguments for looped commands: should we use some sort of microcode
// TODO: process "pin 1 2 3 low 4 5 6 high" correctly via pin bitmap
//
static int cmd_pin(int argc, char **argv) {

// Shortcut to access individual characters in argv[i]
// First character is guaraneed by userinput_tokenize() : tokens are at least 1 character long
// Second character is guaranteed : if we have only 1 character then second character is '\0'
#define X(_Index) argv[i][_Index]

  unsigned int  flags = 0, // Flags to set (i.e. OUTPUT ,INPUT, OPEN_DRAIN, PULL_UP, PULL_DOWN etc)
                i = 2,     // Argument, we start our processing from (0 is the command itself, 1 is a pin number)
                pin;       // Pin number, currently processed by the command (one command can have multiple pin number statements)

  bool  informed = false,               // Did we inform user on how to interrupt this command?
        is_fore = is_foreground_task(); // Foreground or background task? 

  unsigned int count = 1; // Command loop count: default value is "run once"

  // "pin" without arguments shows a valid GPIO range
  if (argc < 2) {
    pin_not_exist_notice(99);
    return 0;
  }

  //first argument must be a GPIO number
  if (!pin_exist((pin = q_atol(argv[1], DEF_BAD)))) 
    return 1;

  
  bool seen_delay = false; // seen "delay" keyword?

  // Repeat whole "pin" command /count/ times; /count/ can be set by the "loop" keyword.
  while ( true ) {

    // Run through "pin NUM arg1, arg2 ... argN" arguments, looking for keywords to execute.
    // Abort if there were errors during next keywords processing. TODO: make "abort"/"gnore" be selectable
    while (i < argc) {

      int ret;
      bool has3;  // do we have 3 letters of the keyword?
      unsigned char level;  // used by "low", "high"

      // has3 == true if memory at argv[i][2] is readable (possibly containing '\0')
      has3 = (X(1) && X(2));

      // Decode next keyword by looking at certain characters
      switch (X(0)) {
        // A pin number
        case '0' ... '9': 
                  if (!pin_exist_silent((pin = /*q_atol(argv[i], DEF_BAD)*/atoi2(argv[i]))))
                    return i;
                  break;
        // aread
        case 'a' : 
                  q_printf("%% GPIO%d : analog %d\r\n", pin, analogRead(pin));
                  break;
        // down 
        case 'd' : 
                  if (X(1) == 'o') {
                    pinForceMode(pin, (flags |= PULLDOWN));
                  } else {
        // delay TIME_MS (Creates *interruptible* delay for X milliseconds.)

                    int duration;

                    if ((i + 1) >= argc) {
                      HELP(q_print("% <e>Delay value expected after keyword \"delay\"</>\r\n"));
                      return i;
                    }
                    i++;

                    duration = atoi(argv[i]);
                    // Display a hint for the first time when delay is longer than 5 seconds.
                    // Any key works instead of <Enter> but Enter works in Arduino Serial Monitor
                    if (!informed && is_fore && (duration > TOO_LONG)) {
                      informed = true;
                      HELP(q_print("% <g>Hint: Press [Enter] to interrupt the command</>\r\n"));
                    }
                    seen_delay = true;
                    // Was interrupted by a keypress or by the "kill" command? Abort whole command then.
                    // For interrupted duration of 0 (i.e. when duration is <1) the returned value is 0xffffffff
                    if (delay_interruptible(duration) != duration) {
has_been_interrupted:                      
                      HELP(q_printf("%% Command \"%s\" has been interrupted\r\n", argv[0]));
                      // TODO: return CMD_FAILED ?
                      return 0;
                    }
                  }
                  break;
        // hold
        case 'h' : 
                  if (unlikely(X(1) == 'o')) {
                    gpio_hold_en((gpio_num_t)pin);
#if SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLP && !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP                    
                    gpio_deep_sleep_hold_en();
#endif                    
                  } else {
        // high
                    level = 1;
pin_set_level:
                    if (pin_is_input_only_pin(pin)) {
                      q_printf("%% <e>Pin %u is **INPUT-ONLY**, can not be set \"%s\"</>\r\n", pin, argv[i]);
                      return i;
                    }
                    // use pinForceMode/digitalForceWrite to not let the pin to be reconfigured (bypass PeriMan)
                    // pinForceMode is not needed because ForceWrite does it
                    flags |= OUTPUT_ONLY;
                    digitalForceWrite(pin, level);
                  }
                  break;
        // in 
        case 'i' :
                  if (likely(X(1) != 'o')) {
                    pinForceMode(pin, (flags |= INPUT));
                  } else {
        // iomux [FUNCTION | gpio]
                    unsigned char function = 0; 

                    // if we have extra arguments, then treat number as IO_MUX function, treat text as special case. 
                    if ((i+1) < argc)
                      function = q_atol(argv[++i],PIN_FUNC_PAD_SELECT_GPIO); 
                    pin_set_iomux_function(pin, function);
                  }
                  break;
        // loop
        case 'l' : //TODO: rearrange "loop" and "low", "low" must be first, as more frequent 
                  if (has3 && X(2) == 'o') {
                    if ((ret = cmd_pin_loop(argc,argv,pin,&i,&count)) != 0)
                      return ret;
                    argc -= 2; // Strip "loop COUNT" arguments. We read them only once and 
                               // do not want to read same number on the next pass
                  } else if (has3 && X(2) == 'a') {
        // load
                    pin_load(pin);
                  } else {
        // low
                    level = 0;
                    goto pin_set_level;
                  }
                  break;
        // matrix [in|out NUMBER] | gpio                  
        case 'm' : 
                  if ((ret = cmd_pin_matrix(argc,argv,pin,&i)) != 0)
                    return ret;
                  break;
        // out
        case 'o' : 
                  if (likely(X(1) != 'p'))
                    flags |= OUTPUT_ONLY;
                  else
        // open
                    flags |= OPEN_DRAIN;
                  pinForceMode(pin, flags);
                  break;

        // pwm FREQ DUTY                  
        case 'p' : 
                  if ((ret = cmd_pin_pwm(argc,argv,pin,&i)) != 0)
                    return ret;
                  break;
        // release
        case 'r' : 
                  if (has3 && X(2) == 'l') {
#if SOC_GPIO_SUPPORT_HOLD_IO_IN_DSLP && !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP                    
                    gpio_deep_sleep_hold_dis();
#endif                    
                    gpio_hold_dis((gpio_num_t)pin);
                  } else if (has3 && X(2) == 's')
        // reset
                    pin_reset(pin);
                  else
        // read
                    q_printf("%% GPIO%d : digital %d\r\n", pin, digitalForceRead(pin));
                  break;

        // seq NUMBER
        case 's' :
                  if (X(1) == 'e') {
                    if ((ret = cmd_pin_sequence(argc,argv,pin,&i)) != 0)
                      return ret;
                  } else
        // save
                  pin_save(pin);
                  break;
        // toggle
        case 't' :
                  level = digitalForceRead(pin) ^ 1;
                  goto pin_set_level;
        // up
        case 'u' : 
                  pinForceMode(pin, (flags |= PULLUP));
                  break;
                  
        // all other stuff which we don't understand
        default: return i;
      };
      i++;  // next keyword
    }       // big fat "while (i < argc)"

    // Only decrement and check count value if it is not zero.
    // Value of zero means "infinity" so while() loop must be infinite as well
    if (count)
      if (--count == 0)
        break;

    // prepare to start over again from argv[1]      
    i = 1;

    // A killpoint for looped foreground commands:
    // Give a chance to cancel whole command if it is looped, before going for the next cycle
    // TODO: only if there were no "delay" which is TOO_LONG
    if (is_fore) {
      if (anykey_pressed())
        goto has_been_interrupted;
    } else
    // A killpoint for looped bg commands, which have no "delay" statement
    // e.g. "pin 2 low high loop infinite &". Otherwise we have to "kill -9" instead of "kill".
    // A killpoint decreases "pin 2 low high loop infinite &" performance from 354kHz down to 151kHz
    if (!seen_delay) {
      uint32_t sig = 0; 
      if (task_wait_for_signal(&sig,0)) {
        //q_print("% Termination signal\r\n");
        if (sig == SIGNAL_TERM || sig == SIGNAL_KILL)
          goto has_been_interrupted;
      }
    }
  } // while ( true )
  return 0;
#undef X
}


#endif // #if COMPILING_ESPSHELL
