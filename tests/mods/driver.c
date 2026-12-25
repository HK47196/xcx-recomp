#include "mod_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
static void report(const char *s) { puts(s); }
static int cancel;
static int cancelled(void) { return cancel; }
int main(int argc,char **argv) {
    if (argc<2) return 2;
    ModPlan *plan=mod_packages_read(argv[1],report);
    if (!plan) { puts("no runtime"); return 0; }
    // Optional snapshot test: replace the file only after native validation has read it.
    if (argc==3) { FILE *f=fopen(argv[2],"wb"); if (!f) return 3; fputs("error('changed after validation')",f); fclose(f); }
    const char *author=getenv("MOD_TEST_AUTHOR");   // author mode with this seed
    if (author) mod_runtime_author((unsigned)strtoul(author,NULL,10));
    ModRuntime *runtime=mod_runtime_start(plan,report,cancelled);
    while (mod_runtime_event(runtime,cancelled)) puts("dispatch deferred");
    const char *game=getenv("MOD_TEST_GAME");
    if (game && !strncmp(game,"bench:",6)) { // game_stub.c's N events: the mod thread's time per event, handlers included
        struct timespec a,b; long n=atol(game+6); timespec_get(&a,TIME_UTC);
        int idle=0,quiet=author?64:4;   // author mode: until held events have come due
        while (idle<quiet) idle = mod_runtime_actions(runtime,cancelled) ? 0 : idle+1;
        timespec_get(&b,TIME_UTC);
        printf("bench lua %ld events: %.1f ns per event\n",n,((b.tv_sec-a.tv_sec)*1e9+(b.tv_nsec-a.tv_nsec))/(double)n);
    } else if (game && author) { // held events come due as the stub's clock moves on: until a long quiet
        int idle=0; while (idle<64) idle = mod_runtime_actions(runtime,cancelled) ? 0 : idle+1;
    } else if (game) for (int i=0;i<8;++i) mod_runtime_actions(runtime,cancelled); // game events (game_stub.c)
    cancel=1;
    mod_runtime_stop(runtime); runtime=NULL;
    mod_runtime_event(runtime,cancelled); mod_runtime_stop(runtime);
    mod_packages_free(plan);
    return 0;
}
