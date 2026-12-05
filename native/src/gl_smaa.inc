/* F1 "SMAA anti-aliasing" for the OpenGL back end: SMAA 1x, Ultra preset (iryoku/smaa, MIT; the
 * reference shader, its licence and the AreaTex/SearchTex tables are in third_party/smaa), the same
 * three passes as d3d11_smaa.inc, run on the game image at its render resolution just before it is
 * blitted to the window (flip, ov_blit_frame):
 *   1. luma edge detection        game image -> edges (RG8)
 *   2. blending weights           edges + AreaTex + SearchTex -> weights (RGBA8)
 *   3. neighbourhood blending     game image + weights -> output (RGBA8)
 * The render targets keep the picture's top row at t = 0, as Direct3D does, and every pass draws one
 * full-screen triangle at the image's own size, so the shader sees exactly what it sees on Windows. */
#include "../third_party/smaa/smaa_shader.h"
#include "../third_party/smaa/AreaTex.h"
#include "../third_party/smaa/SearchTex.h"

static int smaa_on;            /* settings.ini [display] smaa */

static const char k_smaa_glsl_head[]=
"#version 330 core\n"
"#define SMAA_GLSL_3 1\n"
"#define SMAA_PRESET_ULTRA 1\n"
"uniform vec4 SMAA_RT_METRICS;\n";
static const char k_smaa_glsl_vs[]=
"out vec2 uv;out vec2 pix;out vec4 o0;out vec4 o1;out vec4 o2;uniform int smaa_pass;\n"
"void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.0-1.0,0.0,1.0);uv=p;\n"
"  vec4 o[3];pix=vec2(0.0);\n"
"  if(smaa_pass==0)SMAAEdgeDetectionVS(uv,o);\n"
"  else if(smaa_pass==1)SMAABlendingWeightCalculationVS(uv,pix,o);\n"
"  else{SMAANeighborhoodBlendingVS(uv,o[0]);o[1]=o[2]=vec4(0.0);}\n"
"  o0=o[0];o1=o[1];o2=o[2];}\n";
static const char k_smaa_glsl_fs[]=
"in vec2 uv;in vec2 pix;in vec4 o0;in vec4 o1;in vec4 o2;uniform int smaa_pass;\n"
"uniform sampler2D t0;uniform sampler2D t1;uniform sampler2D t2;out vec4 color;\n"
"void main(){vec4 o[3];o[0]=o0;o[1]=o1;o[2]=o2;\n"
"  if(smaa_pass==0)color=vec4(SMAALumaEdgeDetectionPS(uv,o,t0),0.0,0.0);\n"
"  else if(smaa_pass==1)color=SMAABlendingWeightCalculationPS(uv,pix,o,t0,t1,t2,vec4(0.0));\n"
"  else color=vec4(SMAANeighborhoodBlendingPS(uv,o0,t0,t1).rgb,1.0);}\n";

static struct {int fail;GLuint prog,vao,smp,area,search;GLint metrics,pass;
    GLuint tex[3],fbo[3];unsigned w,h;} smaa;   /* tex/fbo: edges, weights, output */

static GLuint smaa_shader(GLenum kind,const char *defs,const char *body)
{
    const char *src[4]={k_smaa_glsl_head,defs,k_smaa_src,body};GLint ok;GLuint id=glCreateShader(kind);
    glShaderSource(id,4,src,NULL);glCompileShader(id);glGetShaderiv(id,GL_COMPILE_STATUS,&ok);
    if(!ok){char log[4096];glGetShaderInfoLog(id,sizeof log,NULL,log);fprintf(stderr,"[GL-SMAA] shader: %s\n",log);glDeleteShader(id);return 0;}
    return id;
}
static GLuint smaa_texture(GLenum internal,GLenum fmt,unsigned w,unsigned h,const void *data)
{
    GLuint t;glGenTextures(1,&t);glBindTexture(GL_TEXTURE_2D,t);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,internal,(GLsizei)w,(GLsizei)h,0,fmt,GL_UNSIGNED_BYTE,data);
    glPixelStorei(GL_UNPACK_ALIGNMENT,4);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    return t;
}
/* Once: the program and the lookup tables. 0: SMAA cannot run here (logged once; the picture is shown without it). */
static int smaa_init(void)
{
    if(smaa.prog)return 1;
    if(smaa.fail)return 0;
    smaa.fail=1;
    Uint64 t0=SDL_GetTicks();
    GLuint vs=smaa_shader(GL_VERTEX_SHADER,"#define SMAA_INCLUDE_VS 1\n#define SMAA_INCLUDE_PS 0\n",k_smaa_glsl_vs);
    GLuint fs=vs?smaa_shader(GL_FRAGMENT_SHADER,"#define SMAA_INCLUDE_VS 0\n#define SMAA_INCLUDE_PS 1\n",k_smaa_glsl_fs):0;
    if(!vs||!fs){if(vs)glDeleteShader(vs);fprintf(stderr,"[GL-SMAA] setup failed, the picture is shown without it\n");return 0;}
    GLuint p=glCreateProgram();GLint ok;
    glAttachShader(p,vs);glAttachShader(p,fs);glLinkProgram(p);glDeleteShader(vs);glDeleteShader(fs);
    glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){char log[4096];glGetProgramInfoLog(p,sizeof log,NULL,log);fprintf(stderr,"[GL-SMAA] link: %s\n",log);glDeleteProgram(p);return 0;}
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p,"t0"),0);glUniform1i(glGetUniformLocation(p,"t1"),1);glUniform1i(glGetUniformLocation(p,"t2"),2);
    smaa.metrics=glGetUniformLocation(p,"SMAA_RT_METRICS");smaa.pass=glGetUniformLocation(p,"smaa_pass");
    glUseProgram(program);
    smaa.area=smaa_texture(GL_RG8,GL_RG,AREATEX_WIDTH,AREATEX_HEIGHT,areaTexBytes);
    smaa.search=smaa_texture(GL_R8,GL_RED,SEARCHTEX_WIDTH,SEARCHTEX_HEIGHT,searchTexBytes);
    glGenVertexArrays(1,&smaa.vao);
    glGenSamplers(1,&smaa.smp);   /* linear, clamped: the game image's own texture state is left alone */
    glSamplerParameteri(smaa.smp,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glSamplerParameteri(smaa.smp,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glSamplerParameteri(smaa.smp,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glSamplerParameteri(smaa.smp,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glActiveTexture(GL_TEXTURE0);pack_invalidate_bindings(0);
    smaa.prog=p;smaa.fail=0;
    fprintf(stderr,"[GL-SMAA] ready (Ultra, %llu ms)\n",(unsigned long long)(SDL_GetTicks()-t0));
    return 1;
}
static void smaa_free_surfaces(void)
{
    if(smaa.tex[0]){glDeleteFramebuffers(3,smaa.fbo);glDeleteTextures(3,smaa.tex);}
    memset(smaa.tex,0,sizeof smaa.tex);memset(smaa.fbo,0,sizeof smaa.fbo);smaa.w=smaa.h=0;
}
/* SMAA over r's (resolved) image. Returns the framebuffer holding the smoothed copy, or r->fbo
 * (SMAA off, or it could not run). Leaves the draw framebuffer unbound-tracked, as the present expects. */
static GLuint smaa_apply(Target *r)
{
    unsigned w=r->w*scale,h=r->h*scale;
    if(!smaa_on||!w||!h||!smaa_init())return r->fbo;
    if(smaa.w!=w||smaa.h!=h||!smaa.tex[0]){
        static const GLenum internal[3]={GL_RG8,GL_RGBA8,GL_RGBA8},fmt[3]={GL_RG,GL_RGBA,GL_RGBA};
        smaa_free_surfaces();
        glGenFramebuffers(3,smaa.fbo);
        for(int i=0;i<3;i++){
            smaa.tex[i]=smaa_texture(internal[i],fmt[i],w,h,NULL);
            glBindFramebuffer(GL_FRAMEBUFFER,smaa.fbo[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,smaa.tex[i],0);
            if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
                fprintf(stderr,"[GL-SMAA] %ux%u surfaces failed, the picture is shown without it\n",w,h);
                smaa_free_surfaces();smaa.fail=1;glDeleteProgram(smaa.prog);smaa.prog=0;
                glBindFramebuffer(GL_FRAMEBUFFER,0);bound_framebuffer=~0u;glActiveTexture(GL_TEXTURE0);pack_invalidate_bindings(0);return r->fbo;}
        }
        smaa.w=w;smaa.h=h;glActiveTexture(GL_TEXTURE0);pack_invalidate_bindings(0);
    }
    GLint old_vao,viewport[4];
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&old_vao);glGetIntegerv(GL_VIEWPORT,viewport);
    glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);
    glColorMask(1,1,1,1);glViewport(0,0,(GLsizei)w,(GLsizei)h);
    glUseProgram(smaa.prog);glBindVertexArray(smaa.vao);
    glUniform4f(smaa.metrics,1.0f/(float)w,1.0f/(float)h,(float)w,(float)h);
    for(unsigned u=0;u<3;u++){glBindSampler(u,smaa.smp);bound_samplers[u]=~0u;}
    /* the edge pass discards pixels with no edge, so both intermediate surfaces start each frame clear */
    glClearColor(0,0,0,0);
    const GLuint in[3][3]={{r->color,0,0},{smaa.tex[0],smaa.area,smaa.search},{r->color,smaa.tex[1],0}};
    for(int pass=0;pass<3;pass++){
        glBindFramebuffer(GL_FRAMEBUFFER,smaa.fbo[pass]);
        if(pass<2)glClear(GL_COLOR_BUFFER_BIT);
        for(unsigned u=0;u<3;u++){glActiveTexture(GL_TEXTURE0+u);glBindTexture(GL_TEXTURE_2D,in[pass][u]);}
        glUniform1i(smaa.pass,pass);
        glDrawArrays(GL_TRIANGLES,0,3);
    }
    for(unsigned u=0;u<3;u++){glActiveTexture(GL_TEXTURE0+u);glBindTexture(GL_TEXTURE_2D,0);glBindSampler(u,0);bound_textures[u]=~0u;}
    glActiveTexture(GL_TEXTURE0+active_texture_unit);
    glBindFramebuffer(GL_FRAMEBUFFER,0);bound_framebuffer=~0u;
    glUseProgram(program);glBindVertexArray((GLuint)old_vao);
    glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
    state_valid=0;
    return smaa.fbo[2];
}
