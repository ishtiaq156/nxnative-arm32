// Headless validation and bring-up entry; the normal app uses the native host bridge.
#include "runtime.h"
#include <chrono>
#include <cstdio>
#include <cstring>
static uint64_t clock_ns(){return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static void log(const char* s){fprintf(stderr,"[arm32] %s\n",s);}
static void progress(const char*,long,long){}
static void run(void (*fn)()){fn();}
static void finish(int){}
int main(int argc,char** argv){if(argc<2)return 2;const dm_arm32_host host={clock_ns,log,progress,run,finish,nullptr};return dm_arm32_run(argv[1],&host,argc>2&&!strcmp(argv[2],"--validate"));}
