/* JOJO item 14: the Windows build's Esc "Do you want to quit?" prompt and F1
 * settings menu, drawn with OpenGL for the Linux backend. While one is open
 * the game is paused inside flip() (as backend_d3d11.c does) and the game
 * sees neutral pads (nhl_input_block). Settings are kept in the same
 * settings.ini the texture pack and the Linux config app use:
 * $XDG_DATA_HOME/nhlhitzpro/settings.ini (~/.local/share/...), [display].
 * An environment variable that is set still wins at start-up, as on Windows. */
#include <sys/stat.h>
#include <unistd.h>
#include "online_menu.h"        /* the F1 menu's ONLINE tab, shared with Windows */
#include "../ui/nhl_ui.h"           /* the menus' drawing, shared with Windows */
#include "gl_ui_font.h"
#include "../overrides/linux/nhl_keymap.h"
#include "nhl_update.h"            /* the update menu (ov_mode 4): nhl_update_linux.c, as backend_d3d11.c */
extern int xbox_InputSdlKeyToVk(int key);          /* keyboard_sdl.c */
extern void nhl_keymap_reload(void);               /* keyboard.c override */
static int ov_page/* 0 VIDEO, 1 CONTROLS, 2 ONLINE */,ov_col,ov_listen,ov_dirty;static unsigned char ov_keys[NHL_KEYMAP_COUNT][2];static char ov_msg[96];
extern volatile int nhl_input_block;
extern void xbox_set_vblank_hz(unsigned hz);
enum{IT_RES,IT_FS,IT_ASPECT,IT_STRETCH,IT_VSYNC,IT_FPS,IT_AA,IT_ANISO,IT_HIRES,IT_CLOSE,IT_QUIT,SET_ITEMS};
static const unsigned SET_FPS_HZ[5]={30,60,120,144,240};   /* no "uncapped": it kept the game at 60 Hz; 240 is the top */
static const char *const SET_LABEL[SET_ITEMS]={"Render scale","Fullscreen","Aspect ratio","Stretch image","VSync","Frame rate","SMAA anti-aliasing","Anisotropic filter","Hi-res textures","CLOSE MENU","QUIT GAME"};
static const char *const SET_RES[5]={"1x  640x480 (Native)","2x  1280x960","3x  1920x1440","4x  2560x1920","5x  3200x2400"};
static const char *const SET_OFFON[2]={"Off","On"};
static const char *const SET_ANISO[5]={"Off","2x","4x","8x","16x"};
static const char *const SET_STRETCH[2]={"Off (keeps shape)","On (fills window)"};
static const char *const SET_ASPECT[NHL_WS_MODES]={"4:3 (original)","16:9 widescreen","16:10 widescreen","21:9 ultrawide"};   /* menu rows 1..4; row 0 is Auto */
/* Aspect ratio setting: 0..3 a fixed shape, NHL_WS_AUTO (the default, also when the key is missing) the shape
 * closest to the desktop mode of the display the window is on (as backend_d3d11.c). */
static int s_aspect_cfg=NHL_WS_AUTO;
static int aspect_detect(void)
{
#ifdef HITZ_SDL3
    const SDL_DisplayMode *m=SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(window));
    return m?nhl_ws_mode_for(m->w,m->h):0;
#else
    SDL_DisplayMode m;
    return SDL_GetDesktopDisplayMode(SDL_GetWindowDisplayIndex(window),&m)==0?nhl_ws_mode_for(m.w,m.h):0;
#endif
}
static int aspect_wanted(void){return s_aspect_cfg==NHL_WS_AUTO?aspect_detect():s_aspect_cfg;}
static const char *const SET_FPS[5]={"30","60 (original)","120","144","240"};
static int ov_mode;            /* 0 none, 1 quit prompt, 2 settings, 3 restart prompt (item 25), 4 update, 5 connection (online) */
static char ov_cwd[4096];
static int ov_qsel,ov_sel,ov_armed;
static int s_stretch,s_vsync,s_fpsi=1,s_hires,s_hires_boot,s_scale_cfg=1;

static int ov_cfg_path(char *o,size_t n)
{
    const char *x=getenv("XDG_DATA_HOME"),*h=getenv("HOME"),*p=getenv("NHLHITZPRO_DATA");char d[3500];
    if(p&&*p)snprintf(d,sizeof d,"%s",p);   /* the portable data folder (play.sh) */
    else if(x&&*x)snprintf(d,sizeof d,"%s/nhlhitzpro",x);else if(h&&*h)snprintf(d,sizeof d,"%s/.local/share/nhlhitzpro",h);else return 0;
    mkdir(d,0755);snprintf(o,n,"%s/settings.ini",d);return 1;
}
static int cfg_get_s(const char *sec,const char *key,int def)
{
    char path[4096],line[512],cur[80]="";FILE *f;int v=def;
    if(!ov_cfg_path(path,sizeof path)||!(f=fopen(path,"r")))return def;
    while(fgets(line,sizeof line,f)){char *s=line,k[80];int x;while(*s==' '||*s=='\t')s++;
        if(*s=='['){char *e=strchr(++s,']');if(e){*e=0;snprintf(cur,sizeof cur,"%s",s);}continue;}
        if(strcasecmp(cur,sec)||sscanf(s,"%79[^=]=%d",k,&x)!=2)continue;
        size_t n=strlen(k);while(n&&(k[n-1]==' '||k[n-1]=='\t'))k[--n]=0;if(!strcasecmp(k,key))v=x;}
    fclose(f);return v;
}
static void cfg_put_s(const char *sec,const char *key,int val)
{
    char path[4096],tmp[4200],line[512],cur[80]="";FILE *f,*o;int done=0,in=0;
    if(!ov_cfg_path(path,sizeof path))return;snprintf(tmp,sizeof tmp,"%s.tmp",path);
    if(!(o=fopen(tmp,"w")))return;
    if((f=fopen(path,"r"))){while(fgets(line,sizeof line,f)){char *s=line,k[80];int x;while(*s==' '||*s=='\t')s++;
        if(*s=='['){if(in&&!done){fprintf(o,"%s=%d\n",key,val);done=1;}
            char c2[80];char *e=strchr(s+1,']');snprintf(c2,sizeof c2,"%.*s",e?(int)(e-s-1):0,s+1);snprintf(cur,sizeof cur,"%s",c2);in=!strcasecmp(cur,sec);fputs(line,o);continue;}
        if(in&&!done&&sscanf(s,"%79[^=]=%d",k,&x)==2){size_t n=strlen(k);while(n&&(k[n-1]==' '||k[n-1]=='\t'))k[--n]=0;
            if(!strcasecmp(k,key)){fprintf(o,"%s=%d\n",key,val);done=1;continue;}}
        fputs(line,o);}fclose(f);}
    if(!done){if(in)fprintf(o,"%s=%d\n",key,val);else fprintf(o,"\n[%s]\n%s=%d\n",sec,key,val);}
    fclose(o);rename(tmp,path);
}
static int cfg_get(const char *k,int d){return cfg_get_s("display",k,d);}
static void cfg_put(const char *k,int v){cfg_put_s("display",k,v);}
/* item 25: remember which variables came from settings.ini so a restart hands the child the launch env, not stale values */
static const char *env_injected[16];static int env_injected_n;
static void env_default(const char *name,int v){char b[32];snprintf(b,sizeof b,"%d",v);
    if(!getenv(name)&&env_injected_n<16)env_injected[env_injected_n++]=name;setenv(name,b,0);}
static int fps_index(int hz){int best=0,bd=1<<30;if(hz<=0||hz>240)hz=240;for(int i=0;i<5;i++){int d=abs((int)SET_FPS_HZ[i]-hz);if(d<bd){bd=d;best=i;}}return best;}
/* The largest rectangle of the picture's shape (4:3, or the chosen widescreen one) in a w x h area. */
static void ov_fit_image(int w,int h,int *vw,int *vh)
{int n,d;nhl_ws_ratio(&n,&d);*vw=w;*vh=w*d/n;if(*vh>h){*vh=h;*vw=h*n/d;}if(s_stretch){*vw=w;*vh=h;}}
/* A normal window keeps its height and takes the shape's width (less height if that does not
 * fit the screen); a fullscreen one keeps its size and the picture is fitted into it. */
static void ov_window_shape(void)
{
    if(SDL_GetWindowFlags(window)&(SDL_WINDOW_FULLSCREEN_DESKTOP|SDL_WINDOW_MAXIMIZED))return;
    int w,h,n,d;SDL_Rect r;SDL_GetWindowSize(window,&w,&h);nhl_ws_ratio(&n,&d);w=h*n/d;
#ifdef HITZ_SDL3
    int have=SDL_GetDisplayUsableBounds(SDL_GetDisplayForWindow(window),&r);
#else
    int have=SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(window),&r)==0;
#endif
    if(have&&r.w>640&&w>r.w){w=r.w;h=w*d/n;}   /* WSLg once reported a 640-wide screen: not believed */
    SDL_SetWindowSize(window,w,h);fprintf(stderr,"[GL] window %dx%d (screen room %dx%d)\n",w,h,have?r.w:0,have?r.h:0);
}
/* Before init() reads its environment: settings.ini fills in what is not set. */
static void ov_restart(void);
/* An online game plays at the host's frame rate (netplay.c np_set_hz, on its network thread): the frame cap follows. */
extern void (*netplay_hz_hook)(unsigned hz);
extern int netplay_on(void);   /* netplay.c */
static void ov_net_hz(unsigned hz){present_hz=hz;next_present_ns=0;}
static void ov_settings_load(void)
{
    netplay_hz_hook=ov_net_hz;
    if(!getcwd(ov_cwd,sizeof ov_cwd))ov_cwd[0]=0;
    om_init(ov_cfg_path,ov_restart);   /* [online]; starting or leaving an online game restarts through ov_restart */
    int present_env=getenv("RECOMP_PRESENT_HZ")!=NULL;
    env_default("RECOMP_RENDER_SCALE",cfg_get("resolution_scale",1));
    env_default("RECOMP_GL_FULLSCREEN",cfg_get("fullscreen",0)!=0);
    {   /* A new install (no settings.ini yet) starts with VSync on, as on Windows: an existing file is left alone. */
        char sp[4096];
        if(ov_cfg_path(sp,sizeof sp)&&access(sp,F_OK)!=0)cfg_put("vsync",1);
    }
    env_default("RECOMP_GL_VSYNC",cfg_get("vsync",1)!=0);   /* on unless the player turned it off */
    env_default("RECOMP_ANISOTROPY",cfg_get("anisotropy",1));
    {int a=cfg_get("smaa",-1);smaa_on=a>=0?a!=0:cfg_get("msaa",1)>1;}   /* an older settings.ini has msaa=1 (off), 2, 4 or 8: any MSAA reads as SMAA on */
    {int hz=cfg_get("frame_rate",60);s_fpsi=fps_index(hz);
     if(!present_env){env_default("RECOMP_PRESENT_HZ",(int)SET_FPS_HZ[s_fpsi]);
        if(SET_FPS_HZ[s_fpsi]!=60)xbox_set_vblank_hz(SET_FPS_HZ[s_fpsi]);}}
    s_stretch=cfg_get("stretch",0)!=0;
    {int a=cfg_get("aspect",NHL_WS_AUTO);s_aspect_cfg=a>=0&&a<NHL_WS_MODES?a:NHL_WS_AUTO;}
    nhl_ws_set(aspect_wanted());if(nhl_ws_mode())ov_window_shape();
    fprintf(stderr,"[GL] aspect: %s%s\n",s_aspect_cfg==NHL_WS_AUTO?"auto -> ":"",nhl_ws_short(nhl_ws_mode()));
    s_hires=getenv("RECOMP_HIRES")?atoi(getenv("RECOMP_HIRES"))!=0:cfg_get_s("textures","enabled",0)!=0;s_hires_boot=s_hires;
    {const char *rs=getenv("RECOMP_RENDER_SCALE");int sc=rs?atoi(rs):cfg_get("resolution_scale",1);if(sc<2&&s_hires){s_hires=0;cfg_put_s("textures","enabled",0);}}   /* item 27: 1x means hi-res off */
}
static void ov_settings_after_init(void)
{
    if(smaa_on)fprintf(stderr,"[GL-SMAA] on\n");
    const char *v=getenv("RECOMP_GL_VSYNC");s_vsync=v&&atoi(v)!=0;
    s_fpsi=fps_index((int)present_hz);s_scale_cfg=(int)scale;
    {const char *s=getenv("RECOMP_RENDER_SCALE");if(s&&atoi(s)>=1&&atoi(s)<=5)s_scale_cfg=atoi(s);}
}
static void ov_apply_swap(void)
{   /* the JOJO item 5 cap-sync choice follows the frame rate, as at start-up */
    const char *cs=getenv("RECOMP_GL_CAP_SYNC");int c=cs?atoi(cs):0;
    int n=present_hz>=59&&present_hz<=61?1:present_hz>=29&&present_hz<=31?2:0;
    cap_sync=0;SDL_GL_SetSwapInterval(s_vsync);
    if(c&&n){int iv=c<0?-n:n;if(SDL_GL_SetSwapInterval(iv)!=0&&iv<0)SDL_GL_SetSwapInterval(iv=n);cap_sync=iv;}
    next_present_ns=0;
}
static int aniso_index(void){return anisotropy>=16?4:anisotropy>=8?3:anisotropy>=4?2:anisotropy>=2?1:0;}
/* item 27: at Render Scale 1x (or with no pack) hi-res is off, dark and skipped, as backend_d3d11.c */
static int set_disabled(int i){return i==IT_HIRES&&(s_scale_cfg<2||!hitz_gl_pack_available(5));}
static int set_count(int i)
{
    switch(i){case IT_RES:case IT_ANISO:return 5;case IT_FPS:return 5;
    case IT_ASPECT:return NHL_WS_MODES+1;case IT_AA:case IT_FS:case IT_STRETCH:case IT_VSYNC:case IT_HIRES:return 2;}return 0;
}
static int set_get(int i)
{
    switch(i){case IT_RES:return s_scale_cfg-1;case IT_FS:return (SDL_GetWindowFlags(window)&SDL_WINDOW_FULLSCREEN_DESKTOP)?1:0;
    case IT_ASPECT:return s_aspect_cfg==NHL_WS_AUTO?0:s_aspect_cfg+1;case IT_STRETCH:return s_stretch;case IT_VSYNC:return s_vsync;case IT_FPS:return s_fpsi;case IT_ANISO:return aniso_index();case IT_AA:return smaa_on;case IT_HIRES:return s_hires;}
    return 0;
}
static const char *set_text(int i)
{
    static char b[96];int v=set_get(i);
    switch(i){
    case IT_RES:return SET_RES[v];
    case IT_ASPECT:if(!v){snprintf(b,sizeof b,"Auto (%s)",nhl_ws_short(nhl_ws_mode()));return b;}return SET_ASPECT[v-1];case IT_STRETCH:return SET_STRETCH[v];case IT_FPS:return SET_FPS[v];case IT_ANISO:return SET_ANISO[v];
    case IT_FS:case IT_VSYNC:case IT_AA:return SET_OFFON[v];
    case IT_HIRES:{   /* JOJO item 24: plain On/Off when it matches this session's pack state */
        if(s_scale_cfg<2)return "Off (Needs 2x+)";   /* item 27: everything applies live */
        if(!hitz_gl_pack_available(5))return "Off (no pack)";
        return SET_OFFON[v];}}
    return "";
}
static void set_put(int i,int v)
{
    switch(i){
    case IT_RES:s_scale_cfg=v+1;cfg_put("resolution_scale",s_scale_cfg);scale_want=(unsigned)s_scale_cfg;
        if(s_scale_cfg<2&&s_hires){s_hires=0;cfg_put_s("textures","enabled",0);hitz_gl_pack_set_live(0);textures_flush();}break;   /* 1x turns hi-res off */   /* item 27: targets rebuilt after this frame */
    case IT_FS:SDL_SetWindowFullscreen(window,v?SDL_WINDOW_FULLSCREEN_DESKTOP:0);cfg_put("fullscreen",v);break;
    case IT_ASPECT:s_aspect_cfg=v?v-1:NHL_WS_AUTO;cfg_put("aspect",s_aspect_cfg);nhl_ws_set(aspect_wanted());ov_window_shape();break;
    case IT_STRETCH:s_stretch=v;cfg_put("stretch",v);break;
    case IT_VSYNC:s_vsync=v;cfg_put("vsync",v);ov_apply_swap();break;
    case IT_FPS:s_fpsi=v;if(!netplay_on())present_hz=SET_FPS_HZ[v];   /* online: the host's rate stays until the game ends */
        cfg_put("frame_rate",(int)SET_FPS_HZ[v]);xbox_set_vblank_hz(SET_FPS_HZ[v]);ov_apply_swap();break;
    case IT_ANISO:{float a=v?(float)(1<<v):1.0f,mx=1;
        if(epoxy_gl_version()>=46||epoxy_has_gl_extension("GL_EXT_texture_filter_anisotropic"))glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT,&mx);
        anisotropy=a>mx?mx:a;aniso_dirty=1;cfg_put("anisotropy",v?1<<v:1);break;}
    case IT_AA:smaa_on=v;cfg_put("smaa",v);break;   /* applied by the next present */
    case IT_HIRES:s_hires=v;cfg_put_s("textures","enabled",v);if(hitz_gl_pack_available(5)){hitz_gl_pack_set_live(v);textures_flush();}break;   /* item 26: live, as on Windows */
    }
}
/* ---- keymap.ini, beside settings.ini (read by overrides/linux/keyboard.c) ---- */
static const char *const OV_KEY_ID[NHL_KEYMAP_COUNT]={
#define X(id,label,k0,k1) #id,
    NHL_KEYMAP(X)
#undef X
};
static const unsigned char OV_KEY_DEFAULT[NHL_KEYMAP_COUNT][2]={
#define X(id,label,k0,k1) {k0,k1},
    NHL_KEYMAP(X)
#undef X
};
static int ov_keys_path(char *o,size_t n)
{
    char *sl;if(!ov_cfg_path(o,n)||!(sl=strrchr(o,'/')))return 0;
    snprintf(sl+1,n-(size_t)(sl+1-o),"keymap.ini");return 1;
}
static void ov_keys_load(void)
{
    char path[4096],line[256];FILE *f;int in=0;
    memcpy(ov_keys,OV_KEY_DEFAULT,sizeof ov_keys);
    if(!ov_keys_path(path,sizeof path)||!(f=fopen(path,"r")))return;
    while(fgets(line,sizeof line,f)){char *s=line,k[80];int v;while(*s==' '||*s=='\t')s++;
        if(*s=='['){in=!strncmp(s,"[keys]",6);continue;}
        if(!in||sscanf(s,"%79[^= \t] = %d",k,&v)!=2||v<0||v>255)continue;
        for(int i=0;i<NHL_KEYMAP_COUNT;i++){size_t n=strlen(OV_KEY_ID[i]);
            if(!strncmp(k,OV_KEY_ID[i],n)&&(!k[n]||!strcmp(k+n,"_alt"))){ov_keys[i][k[n]?1:0]=(unsigned char)v;break;}}}
    fclose(f);
}
static void ov_keys_save(void)
{
    char path[4096],tmp[4200];FILE *f;int ok=0;
    if(ov_keys_path(path,sizeof path)){snprintf(tmp,sizeof tmp,"%s.tmp",path);
        if((f=fopen(tmp,"w"))){fputs("[keys]\n",f);
            for(int i=0;i<NHL_KEYMAP_COUNT;i++)fprintf(f,"%s=%d\n%s_alt=%d\n",OV_KEY_ID[i],ov_keys[i][0],OV_KEY_ID[i],ov_keys[i][1]);
            ok=fclose(f)==0&&rename(tmp,path)==0;}}
    if(!ok)snprintf(ov_msg,sizeof ov_msg,"The keys could not be saved.");
    nhl_keymap_reload();
}
/* ---- drawing: nhl_ui.c draws the menu into a buffer, shown as one texture over the dimmed picture ---- */
static GLuint ov_prog,ov_vao,ov_vbo,ov_tex[2];static GLint ov_usz;
static int ov_pw,ov_ph,ov_px,ov_py;static NuiHits ov_hits;   /* ov_px/py: the panel's top left in the drawable */
/* nhl_ui.h's text: the baked DejaVu atlases, sampled into the buffer */
static float ov_nui_text(NuiCanvas *c,const char *s,float x,float cy,float size,int style,float wide,uint32_t rgb,int draw)
{
    int f=style==NUI_REG?0:1,cw=ui_font[f].cw,ch=ui_font[f].ch,aw=ui_font[f].w;
    const unsigned char *px=ui_font[f].px;
    float k=size/NUI_FONT_SIZE,kx=k*wide*0.88f,w=0;     /* DejaVu is wider than the Windows font */
    for(const char *p=s;*p;p++){int g=(unsigned char)*p;if(g<32||g>126)g='?';g-=32;
        if(draw&&g){
            float gx=x+w-NUI_FONT_PAD*kx,gy=cy-ch*k/2;int u0=g%16*cw,v0=g/16*ch;
            int xa=(int)gx,xb=(int)(gx+cw*kx)+1,ya=(int)gy,yb=(int)(gy+ch*k)+1;
            if(xa<0)xa=0;if(ya<0)ya=0;if(xb>c->w)xb=c->w;if(yb>c->h)yb=c->h;
            for(int y=ya;y<yb;y++)for(int xx=xa;xx<xb;xx++){
                float sum=0;
                for(int j=0;j<3;j++)for(int i=0;i<3;i++){          /* 3 x 3 bilinear samples per pixel */
                    float u=(xx+(i+.5f)/3-gx)/kx-.5f,v=(y+(j+.5f)/3-gy)/k-.5f;
                    if(u<0||v<0||u>=cw-1||v>=ch-1)continue;
                    int iu=(int)u,iv=(int)v;float fu=u-iu,fv=v-iv;
                    const unsigned char *q=px+(size_t)(v0+iv)*aw+u0+iu;
                    sum+=(q[0]*(1-fu)+q[1]*fu)*(1-fv)+(q[aw]*(1-fu)+q[aw+1]*fu)*fv;}
                int a=(int)(sum/9+.5f);if(a<=0)continue;if(a>255)a=255;
                uint32_t *d=&c->px[(size_t)y*c->w+xx],o=*d;int ia=255-a;
                uint32_t r=(((rgb>>16)&255)*a+((o>>16)&255)*ia+127)/255,gg=(((rgb>>8)&255)*a+((o>>8)&255)*ia+127)/255,
                         b=((rgb&255)*a+(o&255)*ia+127)/255,al=a+((o>>24)*ia+127)/255;
                *d=al<<24|r<<16|gg<<8|b;}
        }
        w+=ui_font[f].adv[g]*kx;}
    return w;
}
static void ov_gl_init(void)
{
    if(ov_prog)return;
    static const char *vsrc="#version 330 core\nlayout(location=0) in vec2 p;layout(location=1) in vec2 t;uniform vec2 sz;out vec2 vt;\n"
        "void main(){vt=t;gl_Position=vec4(p.x/sz.x*2.0-1.0,1.0-p.y/sz.y*2.0,0.0,1.0);}\n";
    static const char *fsrc="#version 330 core\nin vec2 vt;uniform sampler2D tx;out vec4 o;\nvoid main(){o=texture(tx,vt);}\n";
    GLuint vs=glCreateShader(GL_VERTEX_SHADER),fs=glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(vs,1,&vsrc,NULL);glCompileShader(vs);glShaderSource(fs,1,&fsrc,NULL);glCompileShader(fs);
    ov_prog=glCreateProgram();glAttachShader(ov_prog,vs);glAttachShader(ov_prog,fs);glLinkProgram(ov_prog);
    {GLint ok=0;glGetProgramiv(ov_prog,GL_LINK_STATUS,&ok);if(!ok)fprintf(stderr,"[GL-OVERLAY] program link failed\n");}
    ov_usz=glGetUniformLocation(ov_prog,"sz");
    glGenVertexArrays(1,&ov_vao);glBindVertexArray(ov_vao);glGenBuffers(1,&ov_vbo);glBindBuffer(GL_ARRAY_BUFFER,ov_vbo);
    glEnableVertexAttribArray(0);glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,16,(void*)0);
    glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,16,(void*)8);
    glGenTextures(2,ov_tex);
    for(int i=0;i<2;i++){glBindTexture(GL_TEXTURE_2D,ov_tex[i]);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);}
}
static void ov_upload(GLuint tex,int w,int h,const uint32_t *px)
{
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    glBindTexture(GL_TEXTURE_2D,tex);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_BGRA,GL_UNSIGNED_INT_8_8_8_8_REV,px);
}
static void ov_quad(GLuint tex,float x0,float y0,float x1,float y1)
{
    float q[24]={x0,y0,0,0, x1,y0,1,0, x1,y1,1,1, x0,y0,0,0, x1,y1,1,1, x0,y1,0,1};
    glBindTexture(GL_TEXTURE_2D,tex);glBufferData(GL_ARRAY_BUFFER,sizeof q,q,GL_STREAM_DRAW);glDrawArrays(GL_TRIANGLES,0,6);
}
/* The online connection screen (netplay.c netplay_conn_screen), as backend_d3d11.c: opens by itself while the game
 * waits for the other player and when the other player left; the game is held meanwhile, so hitz_gl_idle draws it. */
static int net_sel,net_stage,net_waited,net_left;static char net_name[40];
static int upd_sel,upd_offered,upd_drawn;static long long upd_step;static Uint32 upd_installing;
static void upd_fill(NuiUpdate *u)
{
    int st=nhl_update_state();memset(u,0,sizeof *u);
    u->stage=st==NHL_UPD_DOWNLOADING?NUI_UPD_DOWNLOAD:st==NHL_UPD_READY?NUI_UPD_INSTALL:st==NHL_UPD_FAILED?NUI_UPD_FAILED:NUI_UPD_OFFER;
    u->sel=upd_sel;u->version=nhl_update_version();u->have=nhl_update_have();u->msg=nhl_update_error();
    nhl_update_progress(&u->done,&u->total);
}
/* Draws the open menu at pw x ph and uploads it. */
static void ov_render(int pw,int ph,float sc)
{
    uint32_t *buf=(uint32_t*)calloc((size_t)pw*ph,4);if(!buf)return;
    NuiCanvas c;memset(&c,0,sizeof c);c.px=buf;c.w=pw;c.h=ph;c.s=sc;c.text=ov_nui_text;
    if(ov_mode==4){NuiUpdate u;upd_fill(&u);nui_update(&c,&u,&ov_hits);}
    else if(ov_mode==5){NuiNetLost u;memset(&u,0,sizeof u);u.stage=net_stage;u.sel=net_sel;u.name=net_name;u.waited=net_waited;u.left=net_left;nui_netlost(&c,&u,&ov_hits);}
    else if(ov_mode!=2)nui_quit(&c,ov_qsel,&ov_hits);
    else{
        NuiSettings u;static char val[IT_CLOSE][96];memset(&u,0,sizeof u);
        u.f1=1;u.tabs[0]="VIDEO";u.tabs[1]="CONTROLS";u.tabs[2]="ONLINE";u.ntabs=3;u.tab=ov_page;u.page=ov_page==1?NUI_PAGE_CONTROLS:NUI_PAGE_VIDEO;
        u.sel=ov_sel;u.col=ov_col;u.listening=ov_listen;u.keys=(const unsigned char (*)[2])ov_keys;
        if(!ov_page){
            for(int i=0;i<IT_CLOSE;i++){snprintf(val[i],sizeof val[i],"%s",set_text(i));
                u.rows[i].label=SET_LABEL[i];u.rows[i].value=val[i];u.rows[i].disabled=set_disabled(i);}
            u.nrows=IT_CLOSE;u.buttons[0]=SET_LABEL[IT_CLOSE];u.buttons[1]=ov_armed?"PRESS AGAIN":SET_LABEL[IT_QUIT];u.nbuttons=2;}
        u.help=ov_msg[0]?ov_msg:ov_page?"Enter picks a slot, Del clears  -  F1 or Esc closes":"F1 or Esc closes  -  saved at once";
        if(ov_page==2)om_fill(&u);   /* rows, buttons, selection and help */
        nui_settings(&c,&u,&ov_hits);}
    ov_upload(ov_tex[1],pw,ph,buf);free(buf);
}
static void ov_draw(int cw,int ch)
{
    int quit=ov_mode!=2,dw=ov_mode==4?NUI_UPDATE_W:ov_mode==5?NUI_NETLOST_W:quit?NUI_QUIT_W:NUI_F1_W,dh=ov_mode==4?NUI_UPDATE_H:ov_mode==5?NUI_NETLOST_H:quit?NUI_QUIT_H:NUI_F1_H;
    float sc=cw*(quit?0.92f:0.97f)/dw,sy=ch*(quit?dh/576.0f:0.94f)/dh;if(sy<sc)sc=sy;
    int pw=(int)(dw*sc+.5f),ph=(int)(dh*sc+.5f);if(pw<1||ph<1)return;
    ov_gl_init();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);glViewport(0,0,cw,ch);
    glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);
    glColorMask(1,1,1,1);glEnable(GL_BLEND);glBlendEquation(GL_FUNC_ADD);glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);   /* premultiplied */
    glUseProgram(ov_prog);glUniform2f(ov_usz,(float)cw,(float)ch);glUniform1i(glGetUniformLocation(ov_prog,"tx"),0);
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindVertexArray(ov_vao);glBindBuffer(GL_ARRAY_BUFFER,ov_vbo);
    if(ov_dirty||pw!=ov_pw||ph!=ov_ph){
        static const uint32_t dim=0x96000000u;                                       /* black, alpha 150 */
        ov_upload(ov_tex[0],1,1,&dim);ov_render(pw,ph,sc);ov_pw=pw;ov_ph=ph;ov_dirty=0;}
    ov_quad(ov_tex[0],0,0,(float)cw,(float)ch);
    {float x=(float)((cw-pw)/2),y=(float)((ch-ph)/2);ov_px=(cw-pw)/2;ov_py=(ch-ph)/2;ov_quad(ov_tex[1],x,y,x+pw,y+ph);}
    /* hand the backend its state back: everything is re-bound by the next draw */
    glDisable(GL_BLEND);glBindBuffer(GL_ARRAY_BUFFER,vbo);glBindVertexArray(vao);
    program=0;state_valid=0;bound_framebuffer=~0u;viewport_w=viewport_h=0;pack_invalidate_bindings(0);for(int i=0;i<4;i++)bound_samplers[i]=~0u;
}
/* The chat pop-up (online_menu.c om_toast): the friend's message in a card at the top of the picture for a few
 * seconds, over the running game, as backend_d3d11.c toast_tick. Fades in and out by scaling its pixels. */
static GLuint ov_ts_tex;static uint32_t *ov_ts_px,*ov_ts_up;static int ov_ts_w,ov_ts_h,ov_ts_id;static Uint64 ov_ts_t0;
static void ov_toast(int cw,int ch)
{
    char nm[40],tx[80];int id=om_toast(nm,sizeof nm,tx,sizeof tx);
    if(!id||ch<=0){ov_ts_id=0;return;}
    float sc=ch/720.0f;if(sc<0.6f)sc=0.6f;
    int pw=(int)(NUI_TOAST_W*sc+.5f),ph=(int)(NUI_TOAST_H*sc+.5f);if(pw>cw||ph>ch)return;
    ov_gl_init();
    if(!ov_ts_tex){glGenTextures(1,&ov_ts_tex);glBindTexture(GL_TEXTURE_2D,ov_ts_tex);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);}
    if(id!=ov_ts_id||pw!=ov_ts_w||ph!=ov_ts_h){
        uint32_t *b=(uint32_t*)calloc((size_t)pw*ph,4),*u=(uint32_t*)malloc((size_t)pw*ph*4);if(!b||!u){free(b);free(u);return;}
        NuiCanvas c;memset(&c,0,sizeof c);c.px=b;c.w=pw;c.h=ph;c.s=sc;c.text=ov_nui_text;nui_toast(&c,nm,tx);
        free(ov_ts_px);free(ov_ts_up);ov_ts_px=b;ov_ts_up=u;ov_ts_w=pw;ov_ts_h=ph;
        if(id!=ov_ts_id){ov_ts_t0=SDL_GetTicks();fprintf(stderr,"[GL-OVERLAY] chat pop-up: %s\n",tx);}
        ov_ts_id=id;}
    {   /* in over 0.2 s, out over the last 0.5 s of 5 */
        Uint64 age=SDL_GetTicks()-ov_ts_t0;float a=age<200?age/200.0f:age>4500?(5000.0f-(age>5000?5000:age))/500.0f:1.0f;
        int k=(int)(a*256+.5f);size_t i,n=(size_t)pw*ph;
        if(k>=256)memcpy(ov_ts_up,ov_ts_px,n*4);
        else for(i=0;i<n;i++){uint32_t v=ov_ts_px[i];
            ov_ts_up[i]=((((v>>24)&255)*k>>8)<<24)|((((v>>16)&255)*k>>8)<<16)|((((v>>8)&255)*k>>8)<<8)|((v&255)*k>>8);}
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);glViewport(0,0,cw,ch);
    glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);
    glColorMask(1,1,1,1);glEnable(GL_BLEND);glBlendEquation(GL_FUNC_ADD);glBlendFunc(GL_ONE,GL_ONE_MINUS_SRC_ALPHA);   /* premultiplied */
    glUseProgram(ov_prog);glUniform2f(ov_usz,(float)cw,(float)ch);glUniform1i(glGetUniformLocation(ov_prog,"tx"),0);
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindVertexArray(ov_vao);glBindBuffer(GL_ARRAY_BUFFER,ov_vbo);
    ov_upload(ov_ts_tex,pw,ph,ov_ts_up);
    {float x=(float)((cw-pw)/2),y=(float)(ch/28);ov_quad(ov_ts_tex,x,y,x+pw,y+ph);}
    glDisable(GL_BLEND);glBindBuffer(GL_ARRAY_BUFFER,vbo);glBindVertexArray(vao);
    program=0;state_valid=0;bound_framebuffer=~0u;viewport_w=viewport_h=0;pack_invalidate_bindings(0);for(int i=0;i<4;i++)bound_samplers[i]=~0u;
}
extern void xbox_time_pause_begin(void),xbox_time_pause_end(void),xa2_set_muted(int);
/* item 27: as backend_d3d11.c quit_open/quit_close: the guest clocks stop and the sound is muted while an overlay is up */
extern int netplay_on(void);   /* netplay.c */
/* Online (netplay) the game runs on under an overlay: the other player's game waits for this one's input every
 * frame, so a pause would stop both (and end the session after 10 s). This player's pads read neutral meanwhile. */
static int ov_paused;
static void ov_open(int m){if(!ov_mode){ov_paused=!netplay_on();if(ov_paused){xbox_time_pause_begin();xa2_set_muted(1);}fprintf(stderr,"[GL-OVERLAY] %s\n",ov_paused?"pause":"open, game running (online)");}ov_mode=m;ov_qsel=0;ov_armed=0;ov_listen=0;ov_col=0;ov_msg[0]=0;ov_dirty=1;if(m==2){ov_sel=0;ov_keys_load();if(ov_page==2)om_open();}nhl_input_block=1;}
static void ov_close(void){if(ov_mode){if(ov_paused){xa2_set_muted(0);xbox_time_pause_end();}ov_paused=0;fprintf(stderr,"[GL-OVERLAY] resume\n");}ov_mode=0;ov_listen=0;nhl_input_block=0;next_present_ns=0;}
static void ov_quit(const char *why){fprintf(stderr,"[GL-OVERLAY] quit: %s\n",why);fflush(stderr);exit(0);}
static void ov_restart(void)
{   /* settings.ini is written on every change; shut down like exit() would, then exec ourselves */
    char *buf=NULL;size_t n=0,cap=0;FILE *f=fopen("/proc/self/cmdline","rb");
    if(f){int c;while((c=fgetc(f))!=EOF){if(n+1>=cap){cap=cap?cap*2:4096;buf=realloc(buf,cap);}buf[n++]=(char)c;}fclose(f);}
    if(!buf||!n){fprintf(stderr,"[GL-OVERLAY] restart: no cmdline, closing menu\n");free(buf);ov_close();return;}
    buf[n]=0;int argc=0;for(size_t i=0;i<n;i++)if(!buf[i])argc++;
    char **av=calloc((size_t)argc+1,sizeof *av);{size_t i=0;for(int a=0;a<argc;a++){av[a]=buf+i;i+=strlen(buf+i)+1;}}
    fprintf(stderr,"[GL-OVERLAY] restart: relaunching %s\n",av[0]);fflush(stdout);fflush(stderr);
    hitz_gl_pack_shutdown();hitz_linux_performance_shutdown();
    /* Not SDL_Quit: the audio thread is still running and crashed on the closed device. exec ends every other
     * thread at once, and close-on-exec closes the window, audio and netplay sockets with it (the new game
     * binds the same UDP port). */
    for(int fd=3;fd<1024;fd++)fcntl(fd,F_SETFD,FD_CLOEXEC);
    if(ov_cwd[0]&&chdir(ov_cwd)){}
    for(int i=0;i<env_injected_n;i++)unsetenv(env_injected[i]);   /* child re-reads settings.ini */
    execv("/proc/self/exe",av);
    fprintf(stderr,"[GL-OVERLAY] restart: exec failed, exiting\n");fflush(stderr);_exit(1);
}
static void ov_settings_close(void){ov_close();}   /* item 27: no option needs a restart (mode 3 / ov_restart unused) */
enum{OV_UP,OV_DOWN,OV_LEFT,OV_RIGHT,OV_OK,OV_BACK,OV_YES,OV_NO,OV_TAB,OV_CLEAR};
/* The update menu (ov_mode 4): opens by itself once, when the background check finds a newer version. */
static void upd_action(int a)
{
    int st=nhl_update_state();ov_dirty=1;
    if(st==NHL_UPD_OFFER){
        if(a==OV_UP&&upd_sel>0)upd_sel--;else if(a==OV_DOWN&&upd_sel<2)upd_sel++;else if(a==OV_TAB)upd_sel=(upd_sel+1)%3;
        else if(a==OV_OK){if(upd_sel==0){nhl_update_download();return;}if(upd_sel==2)nhl_update_skip();else nhl_update_later();ov_close();}
        else if(a==OV_BACK){nhl_update_later();ov_close();}
    }else if(st==NHL_UPD_DOWNLOADING){if(a==OV_BACK)nhl_update_cancel();}   /* upd_tick closes the menu once it has stopped */
    else if(st==NHL_UPD_FAILED){if(a==OV_OK||a==OV_BACK){nhl_update_later();ov_close();}}
}
/* Each paused frame: progress, a cancelled download's end, and the install (the new AppImage starts the game again). */
static void upd_tick(void)
{
    int st=nhl_update_state();long long d=0,t=0;
    if(st==NHL_UPD_NONE){ov_close();return;}
    if(st==NHL_UPD_READY){
        if(!upd_installing){upd_installing=SDL_GetTicks()|1;ov_dirty=1;return;}
        if(SDL_GetTicks()-upd_installing<400)return;                 /* the "Installing" picture is seen first */
        if(nhl_update_install())ov_quit("update: the new AppImage starts the game again");
        upd_installing=0;st=nhl_update_state();
    }
    nhl_update_progress(&d,&t);
    if(st!=upd_drawn||(d>>18)!=upd_step){upd_drawn=st;upd_step=d>>18;ov_dirty=1;}
}
static void upd_open_poll(void)
{
    if(ov_mode||upd_offered||nhl_update_state()!=NHL_UPD_OFFER)return;
    upd_offered=1;upd_sel=0;upd_drawn=NHL_UPD_OFFER;upd_step=0;upd_installing=0;ov_open(4);
}
static void ov_settings_close(void);
#ifdef HITZ_SDL3
#define HITZ_KEYMOD(e) ((e).key.mod)
#define OV_KMOD_CTRL SDL_KMOD_CTRL
#define OV_KMOD_SHIFT SDL_KMOD_SHIFT
#define OV_KMOD_CAPS SDL_KMOD_CAPS
#else
#define HITZ_KEYMOD(e) ((e).key.keysym.mod)
#define OV_KMOD_CTRL KMOD_CTRL
#define OV_KMOD_SHIFT KMOD_SHIFT
#define OV_KMOD_CAPS KMOD_CAPS
#endif
/* After an ONLINE tab key: close the menu, or go up to the tab row. */
static void ov_online_after(int r)
{
    ov_dirty=1;
    if(r==OM_CLOSE){ov_settings_close();return;}
    if(om_sel()<0){ov_sel=-1;om_set_sel(0);}
}
/* ONLINE tab keys the generic actions do not have: typing, Backspace, Ctrl+V. 1 = taken. */
static int ov_online_key(SDL_Keycode k,int mod)
{
    int ctrl=(mod&OV_KMOD_CTRL)!=0,shift=(mod&OV_KMOD_SHIFT)!=0;
    if(k==SDLK_BACKSPACE){ov_online_after(om_action(OM_BACKSPACE));return 1;}
    if(ctrl&&k==SDLK_v){char *t=SDL_GetClipboardText();if(t){om_paste(t);SDL_free(t);}ov_dirty=1;return 1;}
    if(om_typing()&&!ctrl){   /* the lobby's Message row: letters with Shift / Caps Lock, US punctuation */
        static const char up[]=")!@#$%^&*(";int ch=0;
        if(k>=SDLK_a&&k<=SDLK_z)ch=(int)k-((shift!=((mod&OV_KMOD_CAPS)!=0))?32:0);
        else if(k>=SDLK_0&&k<=SDLK_9)ch=shift?up[k-SDLK_0]:(int)k;
        else if(k==SDLK_SPACE)ch=' ';
        else if(k>32&&k<127){const char *a="`-=[]\\;',./",*b="~_+{}|:\"<>?",*c=strchr(a,(int)k);ch=shift&&c?b[c-a]:(int)k;}
        if(ch){om_char(ch);ov_dirty=1;return 1;}
        return 0;
    }
    if(!om_editing()||ctrl)return 0;
    int ch=0;
    if(k>=SDLK_0&&k<=SDLK_9&&!shift)ch=(int)k;
    else if(k>=SDLK_KP_1&&k<=SDLK_KP_9)ch='1'+(int)(k-SDLK_KP_1);else if(k==SDLK_KP_0)ch='0';
    else if(k>=SDLK_a&&k<=SDLK_z)ch=(int)k;
    else if(k==SDLK_PERIOD||k==SDLK_KP_PERIOD)ch='.';
    else if(k==SDLK_MINUS||k==SDLK_KP_MINUS)ch='-';
    else if(k==SDLK_SEMICOLON&&shift)ch=':';
    if(ch){om_char(ch);ov_dirty=1;return 1;}
    return 0;
}
extern int netplay_conn_screen(char *name,size_t n,int *waited,int *left);extern void netplay_conn_choice(int c);extern void netplay_shutdown(void);
/* Opens, refreshes and closes the connection screen as netplay.c's state says. Per flip and per idle tick. */
static void net_poll(void)
{
    char nm[40];int w=0,l=0,st=netplay_conn_screen(nm,sizeof nm,&w,&l);
    if(!st){if(ov_mode==5)ov_close();return;}
    if(ov_mode!=5){
        if(st==1&&ov_mode==2)return;                              /* waiting: the F1 menu the player opened stays */
        if(ov_mode)ov_close();                                    /* any other menu gives way */
        net_sel=0;net_stage=st;net_waited=w;net_left=l;snprintf(net_name,sizeof net_name,"%s",nm);
        fprintf(stderr,"[GL-OVERLAY] connection screen: %s\n",st==2?"the other player left":"waiting for the other player");
        ov_open(5);return;}
    if(st!=net_stage||w!=net_waited||l!=net_left){if(st!=net_stage)net_sel=0;net_stage=st;net_waited=w;net_left=l;ov_dirty=1;}
}
static void net_action(int a)
{
    if(a==OV_UP&&net_sel>0){net_sel--;ov_dirty=1;}
    else if(a==OV_DOWN&&net_sel<1){net_sel++;ov_dirty=1;}
    else if(a==OV_TAB){net_sel^=1;ov_dirty=1;}
    else if(a==OV_OK){
        if(net_stage==2&&net_sel==1){netplay_shutdown();ov_quit("quit on the connection screen (the other player left)");}
        netplay_conn_choice(net_sel==0?1:2);
        fprintf(stderr,"[GL-OVERLAY] connection screen: %s\n",net_stage==2?"play on alone":net_sel==0?"keep waiting":"stop waiting");}
}
static void ov_action(int a)
{
    if(ov_mode==4){upd_action(a);return;}
    if(ov_mode==5){net_action(a);return;}
    if(ov_mode==3){   /* restart prompt: same keys/buttons as the quit prompt */
        if(a==OV_LEFT||a==OV_RIGHT||a==OV_TAB||a==OV_UP||a==OV_DOWN)ov_qsel^=1;
        else if(a==OV_OK){if(ov_qsel)ov_restart();ov_close();}
        else if(a==OV_YES)ov_restart();
        else if(a==OV_NO||a==OV_BACK)ov_close();
        return;
    }
    ov_dirty=1;
    if(ov_mode==1){
        if(a==OV_LEFT||a==OV_UP)ov_qsel=0;
        else if(a==OV_RIGHT||a==OV_DOWN)ov_qsel=1;
        else if(a==OV_TAB)ov_qsel^=1;
        else if(a==OV_OK){if(ov_qsel)ov_quit("Yes in the quit prompt");ov_close();}
        else if(a==OV_YES)ov_quit("Y in the quit prompt");
        else if(a==OV_NO||a==OV_BACK)ov_close();
        return;
    }
    int n;ov_msg[0]=0;
    if(a==OV_BACK){ov_settings_close();return;}
    if(a==OV_TAB){ov_page=(ov_page+1)%3;if(ov_sel>=0)ov_sel=0;ov_col=0;ov_armed=0;if(ov_page==2){om_open();if(ov_sel<0)om_set_sel(-1);}return;}
    if(ov_sel<0){                                                  /* the tab row */
        int was=ov_page;
        if(a==OV_LEFT&&ov_page>0)ov_page--;else if(a==OV_RIGHT&&ov_page<2)ov_page++;else if(a==OV_DOWN||a==OV_OK){ov_sel=0;if(ov_page==2)om_set_sel(0);}
        if(ov_page==2&&was!=2){om_open();om_set_sel(-1);}
        return;}
    if(ov_page==2){                                                /* ONLINE (online_menu.c) */
        static const int map[]={[OV_UP]=OM_UP,[OV_DOWN]=OM_DOWN,[OV_LEFT]=OM_LEFT,[OV_RIGHT]=OM_RIGHT,[OV_OK]=OM_ENTER,[OV_CLEAR]=OM_CLEAR};
        if(a==OV_UP||a==OV_DOWN||a==OV_LEFT||a==OV_RIGHT||a==OV_OK||a==OV_CLEAR)ov_online_after(om_action(map[a]));
        return;}
    if(ov_page){                                                   /* CONTROLS */
        if(a==OV_UP||a==OV_DOWN||a==OV_LEFT||a==OV_RIGHT)
            nui_key_move(&ov_sel,&ov_col,a==OV_LEFT?-1:a==OV_RIGHT?1:0,a==OV_UP?-1:a==OV_DOWN?1:0,0);
        else if(a==OV_OK){ov_listen=1;snprintf(ov_msg,sizeof ov_msg,"Press the new key  (Esc cancels)");}
        else if(a==OV_CLEAR){ov_keys[nui_key_order[ov_sel]][ov_col]=0;ov_keys_save();}
        return;}
    switch(a){
    case OV_UP:ov_armed=0;do ov_sel--;while(ov_sel>=0&&set_disabled(ov_sel));break;
    case OV_DOWN:ov_armed=0;do{if(ov_sel<SET_ITEMS-1)ov_sel++;}while(set_disabled(ov_sel));break;
    case OV_LEFT:case OV_RIGHT:
        if(ov_sel>=IT_CLOSE){ov_sel=a==OV_LEFT?IT_CLOSE:IT_QUIT;ov_armed=0;}       /* the two buttons are side by side */
        else if((n=set_count(ov_sel))>0)set_put(ov_sel,(set_get(ov_sel)+(a==OV_LEFT?n-1:1))%n);
        break;
    case OV_OK:
        if(ov_sel==IT_CLOSE)ov_settings_close();
        else if(ov_sel==IT_QUIT){if(ov_armed)ov_quit("quit chosen in the settings overlay");ov_armed=1;}
        else if((n=set_count(ov_sel))>0)set_put(ov_sel,(set_get(ov_sel)+1)%n);
        break;
    }
}
/* The key pressed while a slot waits for one; Esc cancels. */
static void ov_listen_key(int vk)
{
    char n[24];ov_dirty=1;
    if(vk==0x1B){ov_listen=0;ov_msg[0]=0;return;}
    nui_key_name(vk,n,sizeof n);
    if(!vk)snprintf(ov_msg,sizeof ov_msg,"The game can't read that key. Press another key.");
    else if(nui_key_reserved(vk)||vk>255)snprintf(ov_msg,sizeof ov_msg,"%s is used by the game itself. Press another key.",n);
    else if(ov_sel>=0&&ov_sel<NUI_KEYS){nui_key_assign(ov_keys,nui_key_order[ov_sel],ov_col,vk);ov_listen=0;ov_msg[0]=0;ov_keys_save();}
}
/* A click in the F1 menu (the only menu with a mouse pointer, backend_gl.c events), as backend_d3d11.c overlay_click.
 * x, y: drawable pixels. */
static void ov_click(int x,int y,int right)
{
    const NuiHit *h=nui_hit(&ov_hits,x-ov_px,y-ov_py);int n;
    if(ov_mode!=2)return;
    if(ov_listen){ov_listen=0;ov_msg[0]=0;ov_dirty=1;}
    if(!h)return;
    ov_dirty=1;ov_msg[0]=0;
    if(ov_page==2&&h->kind!=NUI_HIT_TAB){ov_sel=0;ov_online_after(om_click(h->kind,h->id,right));return;}   /* ONLINE */
    switch(h->kind){
    case NUI_HIT_TAB:ov_page=(h->id+3)%3;if(ov_sel>=0)ov_sel=0;if(ov_page==2){om_open();if(ov_sel<0)om_set_sel(-1);}ov_col=0;ov_armed=0;break;
    case NUI_HIT_ROW:if(!set_disabled(h->id))ov_sel=h->id;ov_armed=0;break;
    case NUI_HIT_PREV:case NUI_HIT_NEXT:
        ov_sel=h->id;if((n=set_count(h->id))>0)set_put(h->id,(set_get(h->id)+(h->kind==NUI_HIT_PREV||right?n-1:1))%n);break;
    case NUI_HIT_KEY:
        ov_sel=h->id;ov_col=h->sub;
        if(right){ov_keys[nui_key_order[h->id]][h->sub]=0;ov_keys_save();}
        else{ov_listen=1;snprintf(ov_msg,sizeof ov_msg,"Press the new key  (Esc cancels)");}
        break;
    case NUI_HIT_BUTTON:if(right)return;ov_sel=IT_CLOSE+h->id;ov_action(OV_OK);break;
    }
}
/* 1 = the event belongs to the overlay (the game does not see it) */
static int ov_event(const SDL_Event *e)
{
    {   /* Auto aspect: the window moved to another display, went fullscreen, or the display's mode changed */
#ifdef HITZ_SDL3
        int recheck=e->type==SDL_EVENT_WINDOW_DISPLAY_CHANGED||e->type==SDL_EVENT_WINDOW_ENTER_FULLSCREEN||
                    e->type==SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED||e->type==SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED;
#else
        int recheck=e->type==SDL_WINDOWEVENT&&e->window.event==SDL_WINDOWEVENT_DISPLAY_CHANGED;
#endif
        if(recheck&&s_aspect_cfg==NHL_WS_AUTO){int m=aspect_detect();
            if(m!=nhl_ws_mode()){nhl_ws_set(m);ov_window_shape();fprintf(stderr,"[GL] aspect: auto -> %s\n",nhl_ws_short(nhl_ws_mode()));}}
    }
    if(e->type==SDL_KEYDOWN){SDL_Keycode k=HITZ_KEYSYM(*e);
        if(!ov_mode){if(e->key.repeat)return 0;if(k==SDLK_ESCAPE){ov_open(1);return 1;}if(k==SDLK_F1){ov_open(2);return 1;}return 0;}
        if(ov_mode==2&&ov_listen){if(!e->key.repeat)ov_listen_key(xbox_InputSdlKeyToVk((int)k));return 1;}
        if(k==SDLK_ESCAPE){if(ov_mode==2)ov_settings_close();else if(ov_mode==4)ov_action(OV_BACK);else if(ov_mode!=5)ov_close();return 1;}
        if(k==SDLK_F1&&(ov_mode==4||ov_mode==5))return 1;
        if(k==SDLK_F1){if(ov_mode==2)ov_settings_close();else if(ov_mode==3)ov_close();else ov_open(2);return 1;}
        if(ov_mode==2&&ov_page==2&&ov_sel<0&&om_chat()&&((k>=SDLK_a&&k<=SDLK_z)||(k>=SDLK_0&&k<=SDLK_9))){   /* the chat: typing on the tab row goes to the message */
            ov_sel=0;om_set_sel(0);ov_online_key(k,(int)HITZ_KEYMOD(*e));ov_dirty=1;return 1;}
        if(ov_mode==2&&ov_page==2&&ov_sel>=0&&ov_online_key(k,(int)HITZ_KEYMOD(*e)))return 1;
        switch(k){case SDLK_UP:ov_action(OV_UP);break;case SDLK_DOWN:ov_action(OV_DOWN);break;case SDLK_LEFT:ov_action(OV_LEFT);break;
        case SDLK_RIGHT:ov_action(OV_RIGHT);break;case SDLK_TAB:ov_action(OV_TAB);break;case SDLK_RETURN:case SDLK_KP_ENTER:case SDLK_SPACE:ov_action(OV_OK);break;
        case SDLK_DELETE:ov_action(OV_CLEAR);break;case SDLK_y:ov_action(OV_YES);break;case SDLK_n:ov_action(OV_NO);break;}
        return 1;
    }
    if(e->type==SDL_KEYUP)return ov_mode!=0;
    if(ov_mode==2&&e->type==SDL_MOUSEBUTTONDOWN){   /* the F1 menu takes the mouse (its pointer shows only then) */
        int ww=1,wh=1,dw=1,dh=1;SDL_GetWindowSize(window,&ww,&wh);SDL_GL_GetDrawableSize(window,&dw,&dh);
        if(e->button.button==SDL_BUTTON_LEFT||e->button.button==SDL_BUTTON_RIGHT)
            ov_click((int)(e->button.x*dw/(ww>0?ww:1)),(int)(e->button.y*dh/(wh>0?wh:1)),e->button.button==SDL_BUTTON_RIGHT);
        return 1;}
    if(ov_mode==2&&(e->type==SDL_MOUSEBUTTONUP||e->type==SDL_MOUSEMOTION||e->type==SDL_MOUSEWHEEL))return 1;
    /* Pad shortcut for F1: hold Back, press Start. The pad driver hides that Start from the game. */
    {static int pad_back=0;
     if(e->type==SDL_CONTROLLERBUTTONUP&&HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_BACK){pad_back=0;return 0;}
     if(e->type==SDL_CONTROLLERBUTTONDOWN){
        if(HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_BACK){pad_back=1;return 0;}
        if(HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_START&&pad_back){
            if(ov_mode==4||ov_mode==5){}else if(ov_mode==2)ov_settings_close();else if(ov_mode==3)ov_close();else ov_open(2);
            return 1;}
     }}
    if(ov_mode==2&&ov_page==2&&om_dial()&&(e->type==SDL_CONTROLLERBUTTONDOWN||e->type==SDL_CONTROLLERBUTTONUP))
        return 1;   /* the letter dial reads the pad itself (ov_pad_poll) */
    if(ov_mode==2&&ov_listen&&e->type==SDL_CONTROLLERBUTTONDOWN){      /* a key is wanted: B or Start cancels */
        if(HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_B||HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_START)ov_listen_key(0x1B);
        return 0;}
    if(ov_mode==2&&ov_page==2&&ov_sel>=0&&e->type==SDL_CONTROLLERBUTTONDOWN&&
       (HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_A||HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_X)){   /* ONLINE: A adds a character, X deletes */
        ov_online_after(om_action(HITZ_PADBUTTON(*e)==SDL_CONTROLLER_BUTTON_A?OM_PAD_A:OM_BACKSPACE));
        return 0;}
    if(ov_mode&&e->type==SDL_CONTROLLERBUTTONDOWN){
        switch(HITZ_PADBUTTON(*e)){case SDL_CONTROLLER_BUTTON_DPAD_UP:ov_action(OV_UP);break;case SDL_CONTROLLER_BUTTON_DPAD_DOWN:ov_action(OV_DOWN);break;
        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:ov_action(OV_LEFT);break;case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:ov_action(OV_RIGHT);break;
        case SDL_CONTROLLER_BUTTON_A:ov_action(OV_OK);break;case SDL_CONTROLLER_BUTTON_B:case SDL_CONTROLLER_BUTTON_START:ov_action(OV_BACK);break;}
        return 0;   /* the pad driver still tracks its state; the game sees neutral pads */
    }
    return 0;
}
static void ov_blit_frame(Target *r,int w,int h)
{
    int vw,vh;ov_fit_image(w,h,&vw,&vh);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);bound_framebuffer=~0u;glDisable(GL_SCISSOR_TEST);glColorMask(1,1,1,1);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);state_valid=0;
    GLuint shown=smaa_apply(r);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,shown);glBlitFramebuffer(0,0,r->w*scale,r->h*scale,(w-vw)/2,(h+vh)/2,(w+vw)/2,(h-vh)/2,GL_COLOR_BUFFER_BIT,GL_LINEAR);
}
static void events(void);
/* The game is paused here while an overlay is open, as in backend_d3d11.c. */
/* Controller 1 for the menus: its button style, and the letter dial on the chat page (online_menu.c om_pad).
 * Every frame while a menu is up. */
extern int hitz_PadStyle(unsigned port);
extern int hitz_PadPeek(unsigned port,unsigned short *buttons,unsigned char *lt,unsigned char *rt,short *lx,short *ly,short *rx,short *ry);
static void ov_pad_poll(void)
{
    static int style=-2;int st=hitz_PadStyle(0);
    if(st!=-2&&st!=style){style=st;nui_pad_style(st);ov_dirty=1;}
    if(!(ov_mode==2&&ov_page==2&&ov_sel>=0))return;
    unsigned short b;unsigned char lt,rt;short lx,ly,rx,ry;
    if(!hitz_PadPeek(0,&b,&lt,&rt,&lx,&ly,&rx,&ry))return;
    if(om_pad(b,lx,ly,rx,ry,lt,rt)&OM_PAD_REDRAW)ov_dirty=1;
}
static void ov_pause(Target *r)
{
    int shot=getenv("RECOMP_OVERLAY_SHOT")!=NULL;
    const char *hv=getenv("RECOMP_OVERLAY_HOLD_MS");Uint32 hold=hv?(Uint32)atoi(hv):0,t0=SDL_GetTicks();   /* test only: auto-close */
    while(ov_mode){if(ov_mode==4){upd_tick();if(!ov_mode)break;}om_poll();ov_pad_poll();if(ov_mode==2&&ov_page==2&&om_tick())ov_dirty=1;if(hold&&SDL_GetTicks()-t0>hold){ov_close();break;}int w,h;SDL_GL_GetDrawableSize(window,&w,&h);
        if(r)ov_blit_frame(r,w,h);else{glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);}
        ov_draw(w,h);SDL_GL_SwapWindow(window);SDL_Delay(8);events();
        if(shot&&ov_mode)SDL_Delay(1);}
    if(aniso_dirty)state_valid=0;
}

/* "Preparing Shaders" (as backend_d3d11.c build_screen): on a first start the prebuild has real compiling to do,
 * and done behind the running game it made the intro stutter. The game then opens on this screen: it fades in from
 * black, the bar runs while the driver's compiler threads build, and it fades back to black, where the game's own
 * boot starts. Esc, Enter, Space, a click, or A/B/Start on a pad plays at once and leaves the rest to the background
 * build, as before. Once per run; later starts never show it (hitz_prebuilt.txt). */
#define BUILD_FADE_MS 300
static void build_draw(float fade,int done,int total)
{
    static int lw,lh,ld=-1,lt=-1;
    int cw,ch;SDL_GL_GetDrawableSize(window,&cw,&ch);
    float sc=cw*0.92f/NUI_BUILD_W,sy=(float)ch/576.0f;if(sy<sc)sc=sy;
    int pw=(int)(NUI_BUILD_W*sc+.5f),ph=(int)(NUI_BUILD_H*sc+.5f);
    ov_gl_init();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);glViewport(0,0,cw,ch);
    glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);
    glColorMask(1,1,1,1);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
    if(pw>0&&ph>0&&fade>0.0f){
        if(pw!=lw||ph!=lh||done!=ld||total!=lt){
            uint32_t *buf=(uint32_t*)calloc((size_t)pw*ph,4);
            if(buf){NuiCanvas c;memset(&c,0,sizeof c);c.px=buf;c.w=pw;c.h=ph;c.s=sc;c.text=ov_nui_text;
                nui_build(&c,done,total);ov_upload(ov_tex[1],pw,ph,buf);free(buf);lw=pw;lh=ph;ld=done;lt=total;}
        }
        /* over black, premultiplied: the panel times the fade */
        glEnable(GL_BLEND);glBlendEquation(GL_FUNC_ADD);glBlendColor(fade,fade,fade,fade);glBlendFunc(GL_CONSTANT_COLOR,GL_ZERO);
        glUseProgram(ov_prog);glUniform2f(ov_usz,(float)cw,(float)ch);glUniform1i(glGetUniformLocation(ov_prog,"tx"),0);
        glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindVertexArray(ov_vao);glBindBuffer(GL_ARRAY_BUFFER,ov_vbo);
        {float x=(float)((cw-pw)/2),y=(float)((ch-ph)/2);ov_quad(ov_tex[1],x,y,x+pw,y+ph);}
        glDisable(GL_BLEND);glBindBuffer(GL_ARRAY_BUFFER,vbo);glBindVertexArray(vao);
    }
    SDL_GL_SwapWindow(window);
    program=0;state_valid=0;bound_framebuffer=~0u;viewport_w=viewport_h=0;pack_invalidate_bindings(0);for(int i=0;i<4;i++)bound_samplers[i]=~0u;
    ov_dirty=1;lw=-1;   /* ov_tex[1] is the menus' texture too */
}
/* 1 = the player asked to play now. Everything else still reaches the input layer (pads being plugged in). */
static int build_events(void)
{
    SDL_Event e;int skip=0;
    while(SDL_PollEvent(&e)){
        if(e.type==SDL_QUIT)exit(0);
        if(e.type==SDL_KEYDOWN){SDL_Keycode k=HITZ_KEYSYM(e);
            if(!e.key.repeat&&(k==SDLK_ESCAPE||k==SDLK_RETURN||k==SDLK_KP_ENTER||k==SDLK_SPACE))skip=1;continue;}
        if(e.type==SDL_KEYUP)continue;
        if(e.type==SDL_MOUSEBUTTONDOWN){skip=1;continue;}
        if(e.type==SDL_CONTROLLERBUTTONDOWN){int b=HITZ_PADBUTTON(e);
            if(b==SDL_CONTROLLER_BUTTON_A||b==SDL_CONTROLLER_BUTTON_B||b==SDL_CONTROLLER_BUTTON_START)skip=1;}
        xbox_InputSdlEvent(&e);
    }
    return skip;
}
static void build_screen(void)
{
    int done,total,skip=0;
    if(!sk_first_start()||!sk_progress(&done,&total))return;
#ifdef HITZ_SDL3
    SDL_SyncWindow(window);   /* a fullscreen start: wait for the window's final size (Wayland applies it later) */
#endif
    fprintf(stderr,"[GL] shaders: first start, preparing %d of %d (game paused)\n",total-done,total);
    xbox_time_pause_begin();xa2_set_muted(1);nhl_input_block=1;sk_hurry=1;
    Uint32 t0=SDL_GetTicks();
    while(!skip){
        sk_poll();
        if(!sk_progress(&done,&total))break;
        Uint32 ms=SDL_GetTicks()-t0;
        build_draw(ms<BUILD_FADE_MS?(float)ms/BUILD_FADE_MS:1.0f,done,total);
        skip=build_events();
        SDL_Delay(8);
    }
    {   /* fade back to black, where the game's boot begins */
        Uint32 f0=SDL_GetTicks(),ms;float from=SDL_GetTicks()-t0<BUILD_FADE_MS?(float)(SDL_GetTicks()-t0)/BUILD_FADE_MS:1.0f;
        sk_progress(&done,&total);
        while((ms=SDL_GetTicks()-f0)<BUILD_FADE_MS){build_draw(from*(1.0f-(float)ms/BUILD_FADE_MS),done,total);build_events();SDL_Delay(8);}
        build_draw(0.0f,done,total);
    }
    sk_hurry=0;
    if(skip)fprintf(stderr,"[GL] shaders: the player went on after %.1f s, %d of %d built, the rest builds in the background\n",
                    (SDL_GetTicks()-t0)/1000.0,done,total);
    else fprintf(stderr,"[GL] shaders: prepared in %.1f s\n",(SDL_GetTicks()-t0)/1000.0);
    xa2_set_muted(0);xbox_time_pause_end();nhl_input_block=0;next_present_ns=0;
}
