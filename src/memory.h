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

#if COMPILING_ESPSHELL
#include <esp_memory_utils.h>

// CONSTANTS

// Region of address space that holds peripherals. These are not defined for Xtensa arch for some reason
// so we do it manually. Values are from TRMs
//
#if CONFIG_IDF_TARGET_ESP32
#  define SOC_PERIPHERAL_LOW  0x3ff70000UL
#  define SOC_PERIPHERAL_HIGH 0x3ff7ffffUL
#elif CONFIG_IDF_TARGET_ESP32S2
#  define SOC_PERIPHERAL_LOW  0x3ff80000UL
#  define SOC_PERIPHERAL_HIGH 0x3ff8ffffUL
#elif CONFIG_IDF_TARGET_ESP32S3
#  define SOC_PERIPHERAL_LOW  0x60000000UL
#  define SOC_PERIPHERAL_HIGH 0x600fdfffUL
#endif

// Final check
#if !defined(SOC_PERIPHERAL_LOW) || !defined(SOC_PERIPHERAL_HIGH)
#  error "SOC_PERIPHERAL_LOW and/or SOC_PERIPHERAL_HIGH are not defined, code review is required"
#endif

// Older ESP-IDF/Arduino core do not expose esp_rtc_dram_match_rtc_iram()
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 5, 4)
#  define esp_rtc_dram_match_rtc_iram() false
#endif


// Gets called by ESP-IDF if memory allocation fails. Registered as a callback
// in espshell_initonce()
//
static void out_of_memory_event(size_t size, uint32_t caps,const char * function_name) {

  if (taskid_arduino_sketch())
    task_suspend(taskid_arduino_sketch());

  // in OOM event we can not call q_printf as it can try to malloc() its output buffer.
  // Instead we call ROM function
  q_rom_printf("\r\n%% <w>💀 Boom! Out of memory in \"%s\" (asked %u bytes, caps: %x)</>\r\n"
           "%% Sketch is suspended, you can resume it with \"resume\" command\r\n",
           function_name,
           size,
           (unsigned int)caps);
}

// Size in KiB of max allowed memory dump length, convar
static int8_t s_dump_lim = 4;

// Display memory contens, starting from /address/: Display /count/ elements of /length/ bytes each.
// We limit the size of any memory dump to 4kB. Higher values are questionable and may create instability
// because of lengthy printfs
//
static int memory_display_content(unsigned char *address,  // starting address
                                  unsigned int count,      // number of elements to display
                                  unsigned char length,    // element size in bytes
                                  bool isu,                // display as unsigned?
                                  bool isf,                // display as floating point numbers?
                                  bool isp,                // display as %p?
                                  bool force_hex) {              // force display as %x

  if ((uint64_t)count * length > (uint64_t)(s_dump_lim < 0 ? 0 : s_dump_lim) * 1024) {

q_printf("%%\r\n"
         "%% You requested to display > %u KiB of binary data. That is too much for a\r\n"
         "%% single screen. If this is exactly what you intended and not just a typo, use\r\n"
         "%% command <i>var s_dump_lim %u</> to increase the limit and try again\r\n",
         s_dump_lim,
         (count * length + 1024) >> 10);             

    return CMD_FAILED;
  }

  // Some memory regions on ESP32-family chips are not byte-accessible: instead these regions can only be read
  // in chunks of 4 bytes; Check if requested memory region is byte-accessible and warn the user
  // if memory can not be read. These memory regions can be read as signed/unsigned int, void * and float
  // because all these types are 4 bytes long. If region is not byte-accesible, then address MUST be
  // aligned to 32 bit boundary or we segfault
  //
  if (!esp_ptr_byte_accessible(address) || !esp_ptr_byte_accessible(address + length * count)) {
    
    if (length != sizeof(uint32_t)) {
      q_printf("%% A memory region within [0x%p..0x%p] is not byte-accessible\r\n"
               "%% Try \"<i>show memory 0x%p %u *</>\" instead to see 4 bytes\r\n",
               address,
               address+length*count,
               address,
               count / 4 + 1);
      return CMD_FAILED;
    }

    if ((uintptr_t)address & 3) {
      q_printf("%% <e>The memory region requires 32-bit aligned access</>\r\n"
               "%% <e>Try address 0x%x instead of %p</>\r\n", (uintptr_t)address & ~3, address);
      return CMD_FAILED;
    }
  }

  // dont print this header when using short form of q  _printhex.
  if (length >= tbl_min_len)
    HELP(q_printf("%% Memory content (starting from %08x, %u bytes)\r\n", (unsigned int)address,length * count));

  // If length == 1 then it is "char". We display unsigned char as ordinary hexdump, and signed as a table
  if (length > 1 || !isu) 
    q_printtable(address, count, length, isu, isf, isp, force_hex);
  else
    q_printhex(address, count * length);

  return 0;
}


// Check pointer and display some if its caps.
//
static void memory_display_ptr_info(const void *a) {

  const char *where = "Cache / Unknown";
  void *diram_alias = NULL;
  bool dma_capable = false, byte_accessible = false;


  // Quick sanity check. Catch misstyped addresses (extra or absent bytes)
  //
  if (!is_valid_address(a,1)) {
    q_print("%<e> Address is not in memory, check the address</>\r\n"
            "% You can view valid address range with \"<i>show memory map</>\"\r\n");
    return ;
  }

  // Collect memory caps
  byte_accessible = esp_ptr_byte_accessible(a);

  if (esp_ptr_external_ram(a)) {
    where = "external SPI RAM";
    dma_capable = esp_ptr_dma_ext_capable(a);
  } else {
    dma_capable = esp_ptr_dma_capable(a);
    if (esp_ptr_in_drom(a)) where =  "SoC internal D-ROM"; else
    if (esp_ptr_in_rom(a)) where =  "SoC internal I-ROM"; else
    if (esp_ptr_in_dram(a)) where =  "SoC internal D-RAM"; else
    if (esp_ptr_in_iram(a)) where =  "SoC internal I-RAM"; else
    if (esp_ptr_in_diram_dram(a)) where = "SoC internal DIRAM,D"; else
    if (esp_ptr_in_diram_iram(a)) { where = "SoC internal DIRAM,I"; diram_alias = esp_ptr_diram_iram_to_dram(a); } else
    if (esp_ptr_in_rtc_iram_fast(a)) where = "SoC internal RTC IRAM (fast)";  else
    if (esp_ptr_in_rtc_dram_fast(a)) { where = "SoC internal RTC DRAM (fast)"; diram_alias = esp_ptr_rtc_dram_to_iram(a); } else
    if (esp_ptr_in_rtc_slow(a)) where = "SoC internal RTC SLOW MEM"; else
    if ( (uintptr_t)a >= SOC_PERIPHERAL_LOW && (uintptr_t)a <= SOC_PERIPHERAL_HIGH) where = "peripheral";
    
    // Display where in internal memory pointer /a/ points
    q_printf("%% The address <i>%p</> belongs to the <i>%s</>\r\n"
             "%% Memory is %sDMA-capable, allows %s\r\n",
             a,
             where,
             dma_capable ? "" : "NOT ",
             byte_accessible ? "unaligned/byte access" : "<i>aligned, 32-bit access only</>");


    if (diram_alias)
      q_printf("%% Dual bus access: accessible via <i>%p</>", diram_alias);
  }
}


// Implementation of "show memory address ARG1 ARG2 ... ARGn"
// This one is called from cmd_show()
//
static int cmd_show_memory_address(int argc, char **argv) {

  unsigned char *address;
  unsigned int count = 256;
  unsigned int length = 1;

  // read the address. NULL will be returned if address is 0 or has incorrect syntax.
  address = (unsigned char *)hex2uintptr(argv[2]);

  // read the rest of arguments if specified
  // If we have numeric arg next to the address - it is the "count", otherwise it is a CTYPE
  int end;
  bool count_is_specified = false,  // user has provided COUNT
        type_is_specified = false,  // "char", "void", "int", "short" ... etc seen
        is_float = false, is_str = false, is_blob = false, is_signed = true,
        isu = false,                // Display unsigned values
        is_hex = false;             // Force hex display

  if (argc > 3) {
    end = 3;
    if (q_isnumeric(argv[3])) {
      count = q_atol(argv[3], count);
      count_is_specified = true;
      end++;
    }

    if (end < argc) {

      end = userinput_read_ctype(argc, argv, end, &length, &is_str, &is_blob, &is_signed, &is_float, NULL);

      //q_printf("end=%d,length=%d,is_str=%d,is_blob=%d,is_signed=%d,is_float=%d)\r\n", end, length, is_str, is_blob, is_signed, is_float);

      if (length > 8 || (length == 0 && !is_str && !is_blob)) {
        q_print("% Sorry, can not parse your type definition\r\n"
                "% Use C syntax: \"<i>char</>\", \"<i>unsigned long long int</>\", \"<i>char *</>\" and so on\r\n");
        return CMD_FAILED;
      }
      type_is_specified = true;
      isu = !is_signed;

      // Type was provided. 
      // Most likely user wants to see *(var), not just 256 bytes of memory content, so if /count/ was not explicitly set, make count = 1
      // or we risk LoadProhibited exception here
      if (!count_is_specified)
        count = 1;

      if (is_blob || is_str)
        length = sizeof(void *);
    }

    if (end < argc) {
      if (!q_strcmp(argv[end],"hex"))
        is_hex = true;
    }
  } else {
      isu = true;
  }

  if (type_is_specified == false)
    isu = true;

  if ((uint64_t)count * length > ESP32_MAX_ADDR || !is_valid_address(address, count * length)) {
    HELP(q_print("% Bad address . Use \"show memory map\" to see valid address ranges\r\n"));
    return 2; //argv[2] is bad
  }

  memory_display_ptr_info(address);

  // TODO: check if memory is byte accessible or not and perform malloc()/read, copy data there and then
  // TODO: display memory content
  //
  return memory_display_content(address,count,length,isu,is_float,is_blob || is_str, is_hex);
}

// "show memory map"
//
static int cmd_show_memory_map(int argc, char **argv) {

  const char *text;

  q_printf("%% <r>SoC memory map: (region name and address range)  </>\r\n"
           "%% Addressable region: [ %p .. %p ]\r\n",
             (void *)(uintptr_t )(ESP32_MIN_ADDR),
             (void *)(uintptr_t )(ESP32_MAX_ADDR));

#if CONFIG_IDF_TARGET_ESP32
  text = "% \r\n"
          "% <d>DATA ROM</>   [0x3F400000 .. 0x3f7fffff]\r\n"
          "% <b>PSRAM</>      [0x3F800000 .. 0x3fbfffff]\r\n"
          "% <i>PERIFERALS</> [0x3ff70000 .. 0x3ff7ffff] (MMIO registers)\r\n"
          "% <b>RTC DRAM</>   [0x3ff80000 .. 0x3ff81fff]\r\n"
          "% <b>DRAM</>       [0x3ffae000 .. 0x3fffffff]\r\n"
          "% <d>CACHE</>      [0x40070000 .. 0x4007ffff]\r\n"
          "% <b>IRAM</>       [0x40080000 .. 0x400a9fff]\r\n"
          "% <b>RTC IRAM</>   [0x400c0000 .. 0x400c1fff]\r\n"
          "% <d>IROM</>       [0x400d0000 .. 0x403fffff]\r\n"
          "% <b>RTC DATA</>   [0x50000000 .. 0x50001fff]\r\n";
#elif CONFIG_IDF_TARGET_ESP32S3
  text = "% \r\n"
          "% <d>DROM</>        [0x3c000000 .. 0x3dffffff] May be shadowed by PSRAM\r\n"
          "% <b>PSRAM</>       [0x3c000000 .. 0x3dffffff] (overlaps DATA ROM!)\r\n"
          "% <b>DRAM</>        [0x3Fc88000 .. 0x3Fcfffff]\r\n"
          "% <b>IRAM</>        [0x40370000 .. 0x403dffff]\r\n"
          "% <d>IROM</>        [0x42000000 .. 0x43ffffff]\r\n"
          "% <b>RTC DATA</>    [0x50000000 .. 0x50001fff]\r\n"
          "% <i>PERIPHERALS</> [0x60000000 .. 0x600fdfff] (MMIO registers)\r\n"
          "% <b>RTC DI-RAM</>  [0x600fe000 .. 0x600fffff]\r\n";
#elif CONFIG_IDF_TARGET_ESP32S2
  text = "% \r\n"
          "% <d>DATA ROM</>   [0x3f000000 .. 0x3ff7ffff]  May be shadowed by PSRAM/CACHE\r\n"
          "% <d>CACHE</>      [0x3f000000 .. 0x3f4fffff] (overlaps data ROM!)\r\n"
          "% <b>PSRAM</>      [0x3f500000 .. 0x3ff7ffff] (overlaps data ROM!)\r\n"
          "% <i>PERIFERALS</> [0x3ff80000 .. 0x3ff8dfff] (MMIO registers)\r\n"
          "% <b>RTC DRAM</>   [0x3ff9e000 .. 0x3ff9ffff]\r\n"
          "% <b>DRAM</>       [0x3ffb0000 .. 0x3fffffff]\r\n"
          "% <b>IRAM</>       [0x40020000 .. 0x4006ffff]\r\n"
          "% <b>RTC IRAM</>   [0x40070000 .. 0x40071fff]\r\n"
          "% <d>IROM</>       [0x40080000 .. 0x407fffff]\r\n"
          "% <b>RTC DATA</>   [0x50000000 .. 0x50001fff]\r\n";
#elif CONFIG_IDF_TARGET_ESP32C3
  text = "% \r\n"
          "% <d>DEBUG</>      [0x20000000 .. 0x27ffffff]\r\n"
          "% <d>DATA ROM</>   [0x3c000000 .. 0x427fffff]\r\n"
          "% <b>DIRAM-D</>    [0x3fc80000 .. 0x3fcdffff]\r\n"
          "% <b>DIRAM-I</>    [0x4037C000 .. 0x403dffff]\r\n"
          "% <d>INST ROM</>   [0x42000000 .. 0x420fffff]\r\n"
          "% <b>RTC IRAM</>   [0x50000000 .. 0x50001fff]\r\n"
          "% <b>RTC DRAM</>   [0x50000000 .. 0x50001fff]\r\n"
          "% <b>RTC DATA</>   [0x50000000 .. 0x50001fff]\r\n"
          "% <i>PERIFERALS</> [0x60000000 .. 0x600fffff] (MMIO registers)\r\n";

#elif CONFIG_IDF_TARGET_ESP32C6
  text = "% \r\n"
          "% <d>CPU SUBSYS</> [0x20000000 .. 0x2fffffff]\r\n"
          "% <b>IRAM</>       [0x40800000 .. 0x4087ffff]\r\n"
          "% <b>DRAM</>       [0x40800000 .. 0x4087ffff]\r\n"
          "% <d>DATA ROM</>   [0x42000000 .. 0x420fffff]\r\n"
          "% <d>INST ROM</>   [0x42000000 .. 0x420fffff]\r\n"
          "% <b>RTC IRAM</>   [0x50000000 .. 0x50003fff]\r\n"
          "% <b>RTC DRAM</>   [0x50000000 .. 0x50003fff]\r\n"
          "% <b>RTC DATA</>   [0x50000000 .. 0x50003fff]\r\n"
          "% <i>PERIFERALS</> [0x60000000 .. 0x600fffff] (MMIO registers)\r\n";
#elif CONFIG_IDF_TARGET_ESP32H2
 text = "% \r\n"
          "% <d>CPU PERI</>   [0x20000000 .. 0x2fffffff]\r\n"
          "% <b>DI-RAM</>     [0x40800000 .. 0x4084ffff]\r\n"
          "% <d>DI-ROM</>     [0x42000000 .. 0x420fffff]\r\n"
          "% <b>RTC DI-RAM</> [0x50000000 .. 0x50000fff] (DRAM, IRAM and DATA)\r\n"
          "% <i>PERIFERALS</> [0x60000000 .. 0x600fffff] (MMIO registers)\r\n";

#elif CONFIG_IDF_TARGET_ESP32H4
  text = "% \r\n"
          "% <d>DEBUG</>      [0x20000000 .. 0x27ffffff]\r\n"
          "% <b>DIRAM-I</>    [0x40810000 .. 0x4085ffff]\r\n"
          "% <b>DIRAM-D</>    [0x40810000 .. 0x4085ffff]\r\n"
          "% <d>DATA ROM</>   [0x42000000 .. 0x43ffffff] May be shadowed by EXTRAM\r\n"
          "% <d>INST ROM</>   [0x42000000 .. 0x43ffffff] May be shadowed by EXTRAM\r\n"
          "% <i>EXT RAM</>    [0x42000000 .. 0x43ffffff] Overlaps D/I ROM!\r\n"
          "% <b>RTC IRAM</>   [0x50000000 .. 0x50003fff]\r\n"
          "% <b>RTC DRAM</>   [0x50000000 .. 0x50003fff]\r\n"
          "% <b>RTC DATA</>   [0x50000000 .. 0x50003fff]\r\n"
          "% <i>PERIFERALS</> [0x60000000 .. 0x600fffff] (MMIO registers)\r\n";
#elif CONFIG_IDF_TARGET_ESP32P4
  text = "% \r\n"
          "% <d>CPU SUBSYS</> [0x20000000 .. 0x2fffffff]\r\n"
          "% <i>TCM</>        [0x30100000 .. 0x30101fff]\r\n"
          "% <g>CPU PERI</>   [0x3ff00000 .. 0x3ff1ffff] (MMIO registers)\r\n"
          "% <b>DIRAM-I</>    [0x4ff00000 .. 0x4ffbffff]\r\n"
          "% <b>DIRAM-D</>    [0x4ff00000 .. 0x4ffbffff]\r\n"
          "% <d>ROM</>        [0x4fc00000 .. 0x4fc1ffff]\r\n"
          "% <i>EXT FLASH</>  [0x40000000 .. 0x43ffffff] (External Flash)\r\n"
          "% <i>EXT RAM</>    [0x48000000 .. 0x4bffffff] (External RAM)\r\n"
          "% <i>PERIFERALS</> [0x50000000 .. 0x500fffff] (MMIO registers)\r\n"
          "% <d>LP ROM</>     [0x50100000 .. 0x50103fff]\r\n"
          "% <b>RTC DIRAM</>  [0x50108000 .. 0x5010ffff] DRAM, IRAM and DATA\r\n"
          "% <b>LP PERI</>    [0x50110000 .. 0x5012ffff]\r\n";
#else
  text = "% <e>Uhm, looks like I don't have a memory map for this CPU</>\r\n"
         "% Go to Github and create a feature request\r\n";
#endif
  q_print( text );
  return 0;
}


// "show memory [ARG1 ARG2 ... ARGn]"
// All show memory commands are handled here. The "show memory" logic is implemented in the function while
// "show memory ADDRESS" and "show memory map" are implemented as separate functions
//
static int cmd_show_memory(int argc, char **argv) {

    if (argc < 3) { // "show memory"
      unsigned int total;

      bool di  = esp_dram_match_iram();
      bool rdi = esp_rtc_dram_match_rtc_iram();

      if (di || rdi) 
        q_printf("%% <r>-- Memory caps --                                     </>\r\n"
                 "%%\r\n"
                 "%s"
                 "%s",
                 di ? "%% Note: <i>DRAM</> and <i>IRAM</> are sharing the same memory space\r\n"
                    : "",
                rdi ? "%% Note: <i>RTC_DRAM</> and <i>RTC_IRAM</> are sharing the same memory space\r\n"
                    : ""
              );

      q_printf( "%% <r>-- Heap information --                                 </>\r\n%%\r\n"
                "%% If using \"malloc()\" (default allocator))\":\r\n"
                "%% <i>%u</> bytes total, <i>%u</> available, %u max per allocation\r\n%%\r\n"
                "%% If using \"heap_caps_malloc(MALLOC_CAP_INTERNAL)\", internal SRAM:\r\n"
                "%% <i>%u</> bytes total,  <i>%u</> available, %u max per allocation\r\n%%\r\n",
                heap_caps_get_total_size(MALLOC_CAP_DEFAULT), 
                heap_caps_get_free_size(MALLOC_CAP_DEFAULT), 
                heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT),
                heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
      
      if ((total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM)) > 0)
        q_printf("%% External SPIRAM detected (available to \"malloc()\"):\r\n"
                "%% Total <i>%u</>Mb, of them <i>%u</> bytes are allocated\r\n",
                total/(1024*1024), total - heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      else
        q_print("% No accessible SPIRAM/PSRAM found. If your board has one then try\r\n"
                "% to change build target in Arduino IDE (<i>Tools->Board</>) or enable\r\n"
                "% PSRAM (<i>Tools->PSRAM:->Enabled</>)\r\n");

      q_print("%\r\n%<r> -- Low watermarks / Heap integrity --                  </>\r\n%\r\n");

      q_printf("%% Internal SRAM  : dropped as low as <i>%u</> bytes, heap integrity check: %s</>\r\n",
               heap_caps_get_minimum_free_size( MALLOC_CAP_INTERNAL ), 
               heap_caps_check_integrity(MALLOC_CAP_INTERNAL, false) ? "<g>PASS" : "<w>FAIL");

      // `total` contains SPIRAM size or 0
      if (total > 0)
        q_printf("%% External SPIRAM: dropped as low as <i>%u</> bytes, heap integrity check: %s</>\r\n",
                 heap_caps_get_minimum_free_size( MALLOC_CAP_SPIRAM ), 
                 heap_caps_check_integrity(MALLOC_CAP_SPIRAM, false) ? "<g>PASS" : "<w>FAIL");


      // Devel: this one gets printed only #if MEMTEST == 1
      q_memleaks(" -- Entries allocated by ESPShell --");
      return 0;
    }
    
    // "show memory ADDRESS ..."
    if (q_isnumeric(argv[2])) 
      return cmd_show_memory_address(argc, argv);

    // "show memory map"
    if (!q_strcmp(argv[2], "map"))
      return cmd_show_memory_map(argc, argv);

    return 2; // unrecognized argv[2]
}

#endif //


