// Compile the actual module entry alongside a conventional host main.
#define main ms_module_entry
#include "../target/esp/main/app.cpp"
