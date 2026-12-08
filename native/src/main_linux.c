/* Native Linux host for the same generated Xbox guest and project fixes. */
#include <xbox/xboxrecomp.h>
#include <SDL2/SDL.h>
#include "gl_texture_pack.h"
#include "linux_performance.h"
#include <errno.h>
#include <fcntl.h>
#include <execinfo.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <ucontext.h>
#include <sys/uio.h>

extern __thread uint32_t g_esp;
extern __thread uint32_t g_eax,g_ebx,g_ecx,g_edx,g_esi,g_edi;
extern ptrdiff_t g_xbox_mem_offset;
extern void xbe_entry_point(void);
extern int recomp_dispatch_init(void);
extern void backend_gl_register(void);
extern void xbox_OhciInit(void);
extern void xbox_path_init(const char *, const char *);
extern void xbox_WatchdogStart(void);
extern MCPXAPUState *g_apu_state;
extern int xbox_PosixMmioFault(void *, uintptr_t);

static void default_env(const char *key, const char *value)
{ if (!getenv(key)) setenv(key, value, 0); }

/* Laptops with two GPUs: Linux renders every program on the one that drives the screen (usually the slower,
 * built-in one) unless asked. So, before SDL starts OpenGL, the game asks for the other one when there is one:
 * Mesa drivers (amdgpu, radeon, nouveau, i915/xe) through DRI_PRIME=pci-<address>, NVIDIA's own driver through
 * its render-offload switches. Nothing changes with one GPU, when the player already set these, or with
 * NHL_GPU=integrated. */
static void prefer_dedicated_gpu(void)
{
    char best[64]="",best_drv[64]="";
    int ncard=0,best_intel=1;
    const char *g=getenv("NHL_GPU");
    if ((g&&!strcmp(g,"integrated"))||getenv("DRI_PRIME")||getenv("__NV_PRIME_RENDER_OFFLOAD")) return;
    for (int i=0;i<16;i++) {
        char p[128],dev[PATH_MAX],link[PATH_MAX],b[32]="";
        int boot=0;
        unsigned vendor=0;
        FILE *f;
        snprintf(p,sizeof p,"/sys/class/drm/card%d/device",i);
        if (!realpath(p,dev)) continue;
        ncard++;
        snprintf(p,sizeof p,"/sys/class/drm/card%d/device/boot_vga",i);
        if ((f=fopen(p,"r"))) { if (fgets(b,sizeof b,f)) boot=atoi(b); fclose(f); }
        snprintf(p,sizeof p,"/sys/class/drm/card%d/device/vendor",i);
        if ((f=fopen(p,"r"))) { if (fgets(b,sizeof b,f)) vendor=(unsigned)strtoul(b,NULL,16); fclose(f); }
        if (boot) continue;                                   /* the one driving the screen: the default anyway */
        snprintf(p,sizeof p,"/sys/class/drm/card%d/device/driver",i);
        ssize_t n=readlink(p,link,sizeof link-1);
        if (n<=0) continue;
        link[n]=0;
        const char *drv=strrchr(link,'/')?strrchr(link,'/')+1:link, *pci=strrchr(dev,'/')?strrchr(dev,'/')+1:dev;
        if (!strcmp(drv,"simple-framebuffer")||!strcmp(drv,"vmwgfx")||!strcmp(drv,"virtio-pci")) continue;
        if (best[0]&&!best_intel) continue;                  /* two candidates: not the Intel one */
        snprintf(best,sizeof best,"%s",pci); snprintf(best_drv,sizeof best_drv,"%s",drv); best_intel=vendor==0x8086;
    }
    if (ncard<2||!best[0]) return;
    if (!strcmp(best_drv,"nvidia")) {
        setenv("__NV_PRIME_RENDER_OFFLOAD","1",1); setenv("__GLX_VENDOR_LIBRARY_NAME","nvidia",1);
        setenv("__VK_LAYER_NV_optimus","NVIDIA_only",1);
        fprintf(stderr,"[GPU] two GPUs: asking for the dedicated NVIDIA one (%s; NHL_GPU=integrated turns this off)\n",best);
    } else {
        char v[80]="pci-";
        size_t k=4;
        for (const char *c=best;*c&&k<sizeof v-1;c++) v[k++]=(*c==':'||*c=='.')?'_':*c;
        v[k]=0;
        setenv("DRI_PRIME",v,1);
        fprintf(stderr,"[GPU] two GPUs: asking for the dedicated one, DRI_PRIME=%s (%s; NHL_GPU=integrated turns this off)\n",v,best_drv);
    }
}

static void crash(int sig, siginfo_t *info, void *ctx)
{
    if (xbox_PosixMmioFault(ctx,(uintptr_t)info->si_addr)) return;
    ucontext_t *uc=ctx;const void *ip=(const void *)uc->uc_mcontext.gregs[REG_RIP];
    unsigned char code[6]={0};struct iovec local={code,sizeof(code)},remote={(void *)ip,sizeof(code)};
    (void)process_vm_readv(getpid(),&local,1,&remote,1,0);
    void *frames[48];
    dprintf(STDERR_FILENO, "[FATAL] signal=%d address=%p guest esp=%08X\n",
            sig, info->si_addr, g_esp);
    dprintf(STDERR_FILENO,"[FATAL] guest eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X\n",g_eax,g_ebx,g_ecx,g_edx,g_esi,g_edi);
    dprintf(STDERR_FILENO,"[FATAL] RIP=%p opcode=%02X %02X %02X %02X %02X %02X\n",ip,code[0],code[1],code[2],code[3],code[4],code[5]);
    backtrace_symbols_fd(frames, backtrace(frames, 48), STDERR_FILENO);
    const char *dump=getenv("RECOMP_CRASH_GUEST_DUMP");
    if(dump&&g_xbox_mem_offset){int fd=open(dump,O_WRONLY|O_CREAT|O_TRUNC,0600);
        if(fd>=0){static unsigned char chunk[65536];
            for(uint32_t offset=0;offset<64u*1024*1024;offset+=sizeof(chunk)){
                memset(chunk,0,sizeof(chunk));struct iovec dst={chunk,sizeof(chunk)},src={(void *)((uintptr_t)g_xbox_mem_offset+offset),sizeof(chunk)};
                (void)process_vm_readv(getpid(),&dst,1,&src,1,0);
                size_t written=0;while(written<sizeof(chunk)){ssize_t n=write(fd,chunk+written,sizeof(chunk)-written);if(n<=0)break;written+=(size_t)n;}
                if(written<sizeof(chunk))break;
            }
            close(fd);
        }
    }
    _exit(128 + sig);
}

static int make_dirs(char *path)
{
    for (char *p=path+1; *p; ++p) if (*p=='/') {
        *p=0;
        if (mkdir(path,0700) && errno!=EEXIST) { *p='/'; return 0; }
        *p='/';
    }
    return !mkdir(path,0700) || errno==EEXIST;
}

#include "nhl_update.h"

/* Netplay: how many pads to plug in, the same on every PC: one per player of the online game. The lobby's
 * NHL_NETPLAY_NAMES has a name for each port in use ("a|b||"), ports from 1 up; without it (the developer
 * switches) 2. */
static const char *netplay_pad_count(void)
{
    const char *n = getenv("NHL_NETPLAY_NAMES");
    int port = 0, last = 0, have = 0;
    if (!n || !*n) return "2";
    for (; ; n++) {
        if (*n == '|' || !*n) { if (have) last = port + 1; port++; have = 0; if (!*n || port >= 4) break; }
        else have = 1;
    }
    return last <= 1 ? "2" : last == 2 ? "2" : last == 3 ? "3" : "4";
}

int main(int argc, char **argv)
{
    if(argc==2&&!strcmp(argv[1],"--build-info")){
        printf("{\"guest_opt_level\":%d}\n",HITZ_GUEST_OPT_LEVEL);return 0;
    }
    char root[PATH_MAX], game[PATH_MAX], xbe[PATH_MAX], saves[PATH_MAX];
    char *slash;
    ssize_t n=readlink("/proc/self/exe",root,sizeof(root)-1);
    if (n<=0) return 1;
    root[n]=0;
    /* Build executable is native/build-linux/<player>. */
    for (int i=0;i<3;i++) { slash=strrchr(root,'/'); if(!slash)return 1; *slash=0; }
    if (argc>1) {
        if (!realpath(argv[1],game)) { perror(argv[1]); return 1; }
    } else snprintf(game,sizeof(game),"%s/game_files",root);
    snprintf(xbe,sizeof(xbe),"%s/default.xbe",game);
    const char *data=getenv("XDG_DATA_HOME"), *home=getenv("HOME");
    const char *portable=getenv("NHLHITZPRO_DATA");   /* <install folder>/data, set by play.sh */
    if (portable && *portable) snprintf(saves,sizeof(saves),"%s/SaveData",portable);
    else if (data && *data) snprintf(saves,sizeof(saves),"%s/nhlhitzpro/SaveData",data);
    else if (home) snprintf(saves,sizeof(saves),"%s/.local/share/nhlhitzpro/SaveData",home);
    else { fprintf(stderr,"Set HOME or XDG_DATA_HOME for saves\n"); return 1; }
    if (!make_dirs(saves)) { perror(saves); return 1; }
    setvbuf(stdout,NULL,_IONBF,0); setvbuf(stderr,NULL,_IONBF,0);
    fprintf(stderr,"=== NHL Hitz Pro — native Linux ===\nGame: %s\nSaves: %s\n",game,saves);
    nhl_update_start(NULL);   /* AppImage: once a day, in the background; shown in the game's menu (nhl_update_linux.c) */
    FILE *f=fopen(xbe,"rb");
    if (!f) { perror(xbe); return 1; }
    fseek(f,0,SEEK_END); long size=ftell(f); rewind(f);
    void *bytes=size>0?malloc((size_t)size):NULL;
    if (!bytes || fread(bytes,1,(size_t)size,f)!=(size_t)size) { fclose(f); free(bytes); return 1; }
    fclose(f);
    struct sigaction sa={0}; sa.sa_sigaction=crash; sa.sa_flags=SA_SIGINFO;
    sigemptyset(&sa.sa_mask); sigaction(SIGSEGV,&sa,NULL); sigaction(SIGBUS,&sa,NULL);
    sigaction(SIGABRT,&sa,NULL);sigaction(SIGILL,&sa,NULL);
    default_env("RECOMP_PB_EXEC","1"); default_env("RECOMP_PB_WALK","dma");
    default_env("RECOMP_UNIMPL_TRAP","1");default_env("RECOMP_STUB_LOG","1");
    default_env("RECOMP_AC97_READY","1"); default_env("RECOMP_USB","1");
    /* Controllers plug in and out while the game runs, controller N being player N, as on
     * Windows (src/main.c). Without it only pad 1 was ever plugged in. */
    /* Netplay (src/netplay.c, NHL_NETPLAY): the lockstep clock, and ports 1 and 2 plugged in
     * from the start on both PCs, fed by the network, as on Windows (src/main.c). */
    if (getenv("NHL_NETPLAY") && *getenv("NHL_NETPLAY")) {
        extern void netplay_init(void);
        extern void netplay_shutdown(void);
        setenv("NHL_DET_VTIME","1",1);
        if (!getenv("RECOMP_USB_PADS")) { unsetenv("RECOMP_USB_HOTPLUG"); setenv("RECOMP_USB_PADS",netplay_pad_count(),1); }
        netplay_init();
        atexit(netplay_shutdown);
        {   /* the guest plays on the host's saves, in a folder of its own (netplay.c) */
            extern void netplay_save_dir(char *dir, size_t n);
            netplay_save_dir(saves,sizeof(saves));
            if (!make_dirs(saves)) { perror(saves); return 1; }
        }
    }
    if (getenv("NHL_DET_VTIME") && atoi(getenv("NHL_DET_VTIME")) > 0) setenv("RECOMP_FLIP_PACING","0",1);
    if (!getenv("RECOMP_USB_PADS")) default_env("RECOMP_USB_HOTPLUG","1");
    default_env("RECOMP_TITLE_KEVENTS","1"); default_env("RECOMP_KEYBOARD","1");
    default_env("RECOMP_DISPATCH_GATE","1"); default_env("RECOMP_DISC_BUFFERED","1");
    default_env("RECOMP_CONTIG_AVOID_IMAGE","1");
    default_env("RECOMP_VBLANK","paced"); default_env("RECOMP_GFX_THREAD","0");
    default_env("RECOMP_D3D11_RC","1");
    default_env("RECOMP_GPU_FFP","1"); default_env("RECOMP_D3D11_GPUVS","1");
    /* Renderer speed switches the AppImage launcher sets; here too, so the game is as fast when started
     * any other way (E6440 Radeon match: ~43 fps without them, 60 with them, 2026-12-06). */
    default_env("RECOMP_GL_VERTEX_UPLOAD","stream"); default_env("RECOMP_GL_VERTEX_INDEXED","1");
    default_env("RECOMP_GL_TEXTURE_WATCH","1"); default_env("RECOMP_GL_TEXTURE_WATCH_CLEAR_EVERY","8");
    default_env("RECOMP_GL_TEXTURE_WATCH_FAST","1"); default_env("RECOMP_GL_TEXTURE_INDEX","1");
    default_env("RECOMP_PB_IDLE_WAIT_US","100");
    /* NVIDIA: the driver's own work runs on its worker thread, so the render thread (which also reads the
     * GPU commands) spends ~15-20% less per draw (Origin GTX 980M, 2026-12). Other drivers ignore it; =0 turns it off. */
    default_env("__GL_THREADED_OPTIMIZATIONS","1");
    default_env("RECOMP_TEXDEC_FAST","1"); default_env("RECOMP_PB_BULK","1");
    default_env("RECOMP_NV_BLIT","1"); default_env("RECOMP_INLINE_SHORTFIX","1");
    default_env("RECOMP_INLINE_FFP","1"); default_env("RECOMP_FLIP_PACING","0");
    default_env("RECOMP_RENDER_PROGRESS","0"); default_env("RECOMP_KERNEL_SUMMARY","0");
    default_env("RECOMP_READ_LOG","0"); default_env("RECOMP_FB_PROBE","0");
    unsetenv("RECOMP_FB_WINDOW");
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS,"1");
    prefer_dedicated_gpu();
    if (SDL_Init(SDL_INIT_VIDEO|SDL_INIT_AUDIO|SDL_INIT_GAMECONTROLLER)) {
        fprintf(stderr,"SDL_Init: %s\n",SDL_GetError()); free(bytes); return 1;
    }
    {   SDL_version linked; SDL_GetVersion(&linked);
        fprintf(stderr,"[BOOT] SDL %u.%u.%u, video driver: %s, audio driver: %s\n",linked.major,linked.minor,linked.patch,
                SDL_GetCurrentVideoDriver()?SDL_GetCurrentVideoDriver():"none",SDL_GetCurrentAudioDriver()?SDL_GetCurrentAudioDriver():"none");
    }
    xbox_InputInit();
    backend_gl_register();
    if (!xbox_MemoryLayoutInit(bytes,(size_t)size)) {
        fprintf(stderr,"Xbox memory mapping failed\n"); return 1;
    }
    g_xbox_mem_offset=xbox_GetMemoryOffset();
    g_apu_state=mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
    xbox_OhciInit();
    xbox_kernel_init();
    xbox_path_init(game,saves);
    xbox_kernel_bridge_init();
    g_esp=XBOX_STACK_TOP;
    if (!recomp_dispatch_init()) fprintf(stderr,"[BOOT] using binary-search dispatch\n");
    xbox_WatchdogStart();
    fprintf(stderr,"[BOOT] starting Xbox entry at 001DB5E3, ESP=%08X\n",g_esp);
    xbe_entry_point();
    hitz_linux_performance_shutdown(); hitz_gl_pack_shutdown();
    xbox_kernel_shutdown(); xbox_MemoryLayoutShutdown(); free(bytes); SDL_Quit();
    fprintf(stderr,"[BOOT] the game ended normally\n");
    return 0;
}
