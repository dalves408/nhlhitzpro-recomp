/* Native GPU vertex execution. The executor owns and packs each input block;
 * no guest memory is retained after draw(). Transform feedback returns the
 * same 29-float record the independent CPU verifier already checks. */
typedef struct {GLuint shader;uint32_t hash,fixed,nslots,prog[NV2A_VSH_SLOTS_MAX][4];int pending;} GlVertexProgram;
static GlVertexProgram vertex_programs[64];
static unsigned vertex_program_count;
static GLuint raw_buffer,feedback_buffer;
#define VERTEX_STREAM_CHUNKS 8      /* 8 x 8 MiB: a busy frame uploads 15-20 MB; at 4 x 4 MiB the render thread waited for the GPU about a third of its time (E6440, AMD) */
#define VERTEX_STREAM_CHUNK_MB 8
static struct {
    GLuint buffer;unsigned char *mapped;size_t alignment,chunk_bytes,used;
    unsigned chunk,nchunks;int attempted;GLsync fences[16];uint64_t wraps,waits,wait_ns;
} vertex_stream;
static const char *vertex_upload_name(int mode)
{return mode==2?"stream":mode==1?"direct":"legacy";}
static int vertex_index_mode(void)
{
    static int mode=-1;static const char *control;static uint64_t checked;
    if(mode<0){const char *v=getenv("RECOMP_GL_VERTEX_INDEXED");mode=v&&atoi(v)!=0;
        control=getenv("RECOMP_GL_VERTEX_INDEX_CONTROL");
        fprintf(stderr,"[GL-VERTEX-INDEX] %s\n",mode?"indexed":"arrays");}
    if(control){uint64_t now=SDL_GetTicks64();if(now-checked>=1000){
        checked=now;FILE *f=fopen(control,"r");char text[24];
        if(f){if(fgets(text,sizeof(text),f)){
            int next=!strncmp(text,"indexed",7)?1:!strncmp(text,"arrays",6)?0:mode;
            if(next!=mode){mode=next;fprintf(stderr,"[GL-VERTEX-INDEX] %s\n",mode?"indexed":"arrays");}
        }fclose(f);}
    }}
    return mode;
}
/* Optional developer control is sampled once a second, never per draw I/O.
 * Both paths replace the buffer's storage, retaining synchronous input ownership. */
static int vertex_upload_mode(void)
{
    static int mode=-1;static const char *control;static uint64_t checked;
    if(mode<0){const char *v=getenv("RECOMP_GL_VERTEX_UPLOAD");
        mode=v&&!strcmp(v,"stream")?2:v&&!strcmp(v,"direct")?1:0;control=getenv("RECOMP_GL_VERTEX_UPLOAD_CONTROL");
        fprintf(stderr,"[GL-VERTEX-UPLOAD] %s\n",vertex_upload_name(mode));}
    if(control){uint64_t now=SDL_GetTicks64();if(now-checked>=1000){
        checked=now;FILE *f=fopen(control,"r");char text[24];
        if(f){if(fgets(text,sizeof(text),f)){
            int next=!strncmp(text,"stream",6)?2:!strncmp(text,"direct",6)?1:!strncmp(text,"legacy",6)?0:mode;
            if(next!=mode){mode=next;fprintf(stderr,"[GL-VERTEX-UPLOAD] %s\n",vertex_upload_name(mode));}
        }fclose(f);}
    }}
    return mode;
}

static int vertex_stream_init(void)
{
    if(!vertex_stream.attempted){
        vertex_stream.attempted=1;
        if(epoxy_gl_version()<44&&!epoxy_has_gl_extension("GL_ARB_buffer_storage"))return 0;
        GLint alignment=0;glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT,&alignment);
        /* RECOMP_GL_STREAM_CHUNKS x RECOMP_GL_STREAM_CHUNK_MB (testing; defaults above). A frame that uploads
         * more than the ring minus one chunk waits for the GPU to finish its own earlier draws. */
        {const char *v=getenv("RECOMP_GL_STREAM_CHUNKS");int n=v?atoi(v):VERTEX_STREAM_CHUNKS;vertex_stream.nchunks=n<2?2:n>16?16:(unsigned)n;
         v=getenv("RECOMP_GL_STREAM_CHUNK_MB");int mb=v?atoi(v):VERTEX_STREAM_CHUNK_MB;vertex_stream.chunk_bytes=(size_t)(mb<1?1:mb>64?64:mb)<<20;}
        if(alignment<1||vertex_stream.chunk_bytes%(unsigned)alignment)return 0;
        vertex_stream.alignment=(size_t)alignment;
        const GLbitfield flags=GL_MAP_WRITE_BIT|GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT;
        glGenBuffers(1,&vertex_stream.buffer);glBindBuffer(GL_SHADER_STORAGE_BUFFER,vertex_stream.buffer);
        glBufferStorage(GL_SHADER_STORAGE_BUFFER,vertex_stream.chunk_bytes*vertex_stream.nchunks,NULL,flags|GL_CLIENT_STORAGE_BIT);
        vertex_stream.mapped=glMapBufferRange(GL_SHADER_STORAGE_BUFFER,0,vertex_stream.chunk_bytes*vertex_stream.nchunks,flags);
        if(!vertex_stream.mapped){
            fprintf(stderr,"[GL-VERTEX-STREAM] unavailable (GL error %x); legacy fallback\n",glGetError());
            glDeleteBuffers(1,&vertex_stream.buffer);vertex_stream.buffer=0;return 0;
        }
        fprintf(stderr,"[GL-VERTEX-STREAM] %zu MiB, %u fenced chunks\n",vertex_stream.chunk_bytes*vertex_stream.nchunks>>20,vertex_stream.nchunks);
    }
    return vertex_stream.mapped!=NULL;
}
/* Room for `bytes` in the current chunk (moving to the next, fenced chunk if needed).
 * Returns the offset of that room in the buffer; vertex_stream.used is not advanced. */
static int vertex_stream_place(size_t bytes,GLintptr *offset)
{
    if(!vertex_stream_init()||bytes>vertex_stream.chunk_bytes)return 0;
    size_t at=(vertex_stream.used+vertex_stream.alignment-1)/vertex_stream.alignment*vertex_stream.alignment;
    if(at+bytes>vertex_stream.chunk_bytes){
        vertex_stream.fences[vertex_stream.chunk]=glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
        if(!vertex_stream.fences[vertex_stream.chunk])glFinish();
        vertex_stream.chunk=(vertex_stream.chunk+1)%vertex_stream.nchunks;vertex_stream.wraps++;
        GLsync fence=vertex_stream.fences[vertex_stream.chunk];
        if(fence){GLenum result=glClientWaitSync(fence,GL_SYNC_FLUSH_COMMANDS_BIT,0);
            if(result==GL_TIMEOUT_EXPIRED){uint64_t t0=SDL_GetPerformanceCounter();vertex_stream.waits++;   /* the GPU is behind */
                do{result=glClientWaitSync(fence,GL_SYNC_FLUSH_COMMANDS_BIT,1000000);}while(result==GL_TIMEOUT_EXPIRED);
                vertex_stream.wait_ns+=(SDL_GetPerformanceCounter()-t0)*1000000000ull/SDL_GetPerformanceFrequency();}
            if(result==GL_WAIT_FAILED)fatal("vertex upload fence failed");
            glDeleteSync(fence);vertex_stream.fences[vertex_stream.chunk]=NULL;
        }
        vertex_stream.used=at=0;
    }
    *offset=(GLintptr)(vertex_stream.chunk*vertex_stream.chunk_bytes+at);
    return 1;
}
/* In-place packing (nv2a_gvs_exec.inc): the executor packs the block straight into
 * the ring at the reserved place; vertex_stream_upload then only commits it. */
static unsigned char *ring_reserved;static GLintptr ring_reserved_offset;static size_t ring_reserved_bytes;
void *nv2a_gpuvs_ring_reserve(size_t bytes)
{
    ring_reserved=NULL;
    if(vertex_upload_mode()!=2)return NULL;
    bytes=(bytes+3)&~(size_t)3;
    GLintptr off;if(!vertex_stream_place(bytes,&off))return NULL;
    ring_reserved=vertex_stream.mapped+off;ring_reserved_offset=off;ring_reserved_bytes=bytes;
    return ring_reserved;
}
/* Constant reuse (nv2a_gvs_exec.inc): where the last program draw's constants are in the ring. Only a block in
 * the same chunk may point at them, so the chunk's fence covers both. */
static uint32_t cs_gen;static GLintptr cs_off;static unsigned cs_chunk;static int cs_valid;
int nv2a_gpuvs_const_shared(uint32_t gen,const void *block)
{
    return cs_valid&&gen==cs_gen&&block&&block==(const void *)ring_reserved&&vertex_stream.chunk_bytes
        &&(unsigned)(ring_reserved_offset/(GLintptr)vertex_stream.chunk_bytes)==cs_chunk&&vertex_stream.chunk==cs_chunk;
}
static int vertex_stream_upload(const Nv2aGpuVs *e,GLintptr *offset)
{
    size_t bytes=((size_t)e->block_bytes+3)&~(size_t)3;
    if(ring_reserved&&e->block==ring_reserved&&bytes<=ring_reserved_bytes){
        *offset=ring_reserved_offset;ring_reserved=NULL;
        if(bytes>e->block_bytes)memset(vertex_stream.mapped+*offset+e->block_bytes,0,bytes-e->block_bytes);
    }else{
        ring_reserved=NULL;
        if(!vertex_stream_place(bytes,offset))return 0;
        if(bytes>e->block_bytes)memset(vertex_stream.mapped+*offset+e->block_bytes,0,bytes-e->block_bytes);
        memcpy(vertex_stream.mapped+*offset,e->block,e->block_bytes);
    }
    vertex_stream.used=(size_t)*offset-vertex_stream.chunk*vertex_stream.chunk_bytes+bytes;
    /* Coherent client writes are visible to subsequent draws. Fences protect
     * storage reuse, including when the mode is switched between frames. */
    glBindBufferRange(GL_SHADER_STORAGE_BUFFER,0,vertex_stream.buffer,*offset,bytes);
    return 1;
}

static char *read_shader_file(const char *name)
{
    char path[4096];
    char executable[4096];
    FILE *f = NULL;
    ssize_t npath = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (npath > 0 && (size_t)npath < sizeof(executable) - 1) {
        executable[npath] = 0;
        char *slash = strrchr(executable, '/');
        if (slash) {
            *slash = 0;
            if (snprintf(path, sizeof(path), "%s/shaders/%s", executable, name) < (int)sizeof(path))
                f = fopen(path, "rb");
            /* installed and dev trees: <native>/build-linux/<player> next to <native>/src/shaders,
               whatever the working directory and whatever path the build was configured with */
            if (!f && snprintf(path, sizeof(path), "%s/../src/shaders/%s", executable, name) < (int)sizeof(path))
                f = fopen(path, "rb");
        }
    }
    if (!f) {
        if (snprintf(path, sizeof(path), "%s/%s", HITZ_SHADER_DIR, name) >= (int)sizeof(path))
            return NULL;
        f = fopen(path, "rb");
    }
    if (!f) { fprintf(stderr, "[GL] cannot read shader file %s (last tried %s)\n", name, path); return NULL; }
    if(fseek(f,0,SEEK_END)){fclose(f);return NULL;}
    long n=ftell(f);
    if(n<0||fseek(f,0,SEEK_SET)){fclose(f);return NULL;}
    char *p=malloc((size_t)n+1);
    if(p&&fread(p,1,(size_t)n,f)==(size_t)n)p[n]=0;
    else {free(p);p=NULL;}fclose(f);return p;
}
static void prewarm_note_vs(const Nv2aGpuVs *e);
extern uint64_t nv2a_vsh_program_stamp(void) __attribute__((weak));
static int prewarm_replaying;   /* gl_shader_prewarm.inc: replayed programs are not the live one */
static GLuint gpu_vertex_shader_find(const Nv2aGpuVs *e);
static GLuint gpu_vertex_shader(const Nv2aGpuVs *e)
{
    /* The live program is unchanged since the last lookup: same shader (see nv2a_vsh_program_stamp). */
    static uint64_t last_stamp=~0ull;static GLuint last_vs;
    if(!e->fixed_function&&nv2a_vsh_program_stamp&&!prewarm_replaying){
        uint64_t st=nv2a_vsh_program_stamp();
        if(st==last_stamp&&last_vs)return last_vs;
        GLuint vs=gpu_vertex_shader_find(e);last_stamp=vs?st:~0ull;last_vs=vs;return vs;
    }
    return gpu_vertex_shader_find(e);
}
static GLuint gpu_vertex_shader_find(const Nv2aGpuVs *e)
{
    init();if(epoxy_gl_version()<43||e->nslots>NV2A_VSH_SLOTS_MAX)return 0;
    for(unsigned i=0;i<vertex_program_count;i++){
        GlVertexProgram *v=&vertex_programs[i];
        if(v->fixed==e->fixed_function&&(v->fixed||(v->hash==e->hash&&v->nslots==e->nslots&&!memcmp(v->prog,e->prog,e->nslots*16)))){
            if(v->pending){extern void vertex_program_finish(GlVertexProgram *);vertex_program_finish(v);}   /* prebuilt, not checked yet */
            return v->shader;}
    }
    if(vertex_program_count>=64||program_count>=512)return 0;
    GlVertexProgram *v=&vertex_programs[vertex_program_count++];
    v->hash=e->hash;v->fixed=e->fixed_function;v->nslots=e->nslots;memcpy(v->prog,e->prog,e->nslots*16);
    char *wrapper=read_shader_file("gpu.vert"),*body=NULL;
    if(e->fixed_function)body=read_shader_file("ffp.glsl");
    else {body=malloc(65536);if(body&&!nv2a_vsh_gen_glsl(e,body,65536)){free(body);body=NULL;}}
    if(!wrapper||!body){free(wrapper);free(body);return 0;}
    char *marker=strstr(wrapper,"//@@BODY@@");
    if(!marker){free(wrapper);free(body);return 0;}
    *marker=0;const char *tail=marker+strlen("//@@BODY@@");
    size_t len=strlen(wrapper)+strlen(body)+strlen(tail)+1;char *src=malloc(len);
    if(!src){free(wrapper);free(body);return 0;}
    snprintf(src,len,"%s%s%s",wrapper,body,tail);free(wrapper);free(body);
    GLuint vs=glCreateShader(GL_VERTEX_SHADER);glShaderSource(vs,1,(const char *const *)&src,NULL);glCompileShader(vs);free(src);
    GLint ok=1;{extern int sk_defer;if(!sk_defer)glGetShaderiv(vs,GL_COMPILE_STATUS,&ok);}   /* prebuild reads it in sk_finish_all */
    if(!ok){char log[8192];glGetShaderInfoLog(vs,sizeof(log),NULL,log);fprintf(stderr,"[GL-GPUVS] CPU fallback: %s\n",log);glDeleteShader(vs);return 0;}
    v->shader=vs;{extern int sk_defer;v->pending=sk_defer;}prewarm_note_vs(e);
    /* Reserve a correct generic fragment fallback before specialization cache fills. */
    make_program(fragment_source,vs);
    fprintf(stderr,"[GL-GPUVS] shader=%u fixed=%u slots=%u\n",vertex_program_count,e->fixed_function,e->nslots);
    return vs;
}
int nv2a_gpuvs_probe(const Nv2aGpuVs *e){return gpu_vertex_shader(e)!=0;}

static void gpu_vertex_draw(const Nv2aGpuVs *e,uint32_t count)
{
    GLintptr offset=0;GLuint input_buffer=vertex_stream.buffer;
    int mode=vertex_upload_mode();
    if(mode==2&&vertex_stream_upload(e,&offset)){
        input_buffer=vertex_stream.buffer;
        unsigned ch=(unsigned)(offset/(GLintptr)vertex_stream.chunk_bytes);
        int shared=e->const_shared&&cs_valid&&ch==cs_chunk;
        if(e->const_shared&&!shared)memcpy(vertex_stream.mapped+offset+GVS_OFF_CONST,e->const_src,GVS_OFF_ATTR);   /* moved: own copy */
        if(shared)glBindBufferRange(GL_SHADER_STORAGE_BUFFER,1,vertex_stream.buffer,cs_off,GVS_OFF_ATTR);
        else {glBindBufferRange(GL_SHADER_STORAGE_BUFFER,1,vertex_stream.buffer,offset,GVS_OFF_ATTR);
            if(!e->fixed_function){cs_gen=e->const_gen;cs_off=offset;cs_chunk=ch;cs_valid=1;}}
    }else {
        cs_valid=0;
        if(!raw_buffer)glGenBuffers(1,&raw_buffer);input_buffer=raw_buffer;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER,raw_buffer);
        if(mode==1&&!(e->block_bytes&3u))
            glBufferData(GL_SHADER_STORAGE_BUFFER,e->block_bytes,e->block,GL_STREAM_DRAW);
        else {
            /* Odd byte spans retain padded storage without reading past the input. */
            glBufferData(GL_SHADER_STORAGE_BUFFER,(e->block_bytes+3u)&~3u,NULL,GL_STREAM_DRAW);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER,0,e->block_bytes,e->block);
        }
        if(e->const_shared)glBufferSubData(GL_SHADER_STORAGE_BUFFER,GVS_OFF_CONST,GVS_OFF_ATTR,e->const_src);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,0,raw_buffer);
        glBindBufferRange(GL_SHADER_STORAGE_BUFFER,1,raw_buffer,0,GVS_OFF_ATTR);
    }
    int indexed=vertex_index_mode();uniform1ui(U_GINDEXED,indexed);
    uniform2f(U_GAA,e->aa_sx,e->aa_sy);uniform1ui(U_GFOGMODE,e->fog_mode);
    uniform1f(U_GFPX,e->fog_px);uniform1f(U_GFPY,e->fog_py);
    int verify=e->verify&&e->verify_out;
    if(e->verify_count)*e->verify_count=0;
    if(verify){if(!feedback_buffer)glGenBuffers(1,&feedback_buffer);
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER,feedback_buffer);glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER,(size_t)count*29*4,NULL,GL_STREAM_READ);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER,0,feedback_buffer);glBeginTransformFeedback(GL_TRIANGLES);}
    if(indexed){
        /* The packed list already contains actual guest vertex indices.
         * Reuse it as an element buffer so the GPU can cache transformed vertices. */
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,input_buffer);
        glDrawElements(GL_TRIANGLES,count,GL_UNSIGNED_INT,(const void *)(uintptr_t)(offset+GVS_OFF_IDX));
    }else glDrawArrays(GL_TRIANGLES,0,count);
    if(verify){glEndTransformFeedback();uint32_t n=count<4096?count:4096;
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER,feedback_buffer);glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER,0,(size_t)n*29*4,e->verify_out);
        if(e->verify_count)*e->verify_count=n;glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER,0,0);}
}
