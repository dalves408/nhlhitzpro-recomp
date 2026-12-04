/* Shader prebuild and shader keys (GL back end).
 *
 * A "shader key" is everything needed to build one shader without playing to it:
 *   V <fixed> <hash> <nslots> <input_mask> <program words...>   a GPU vertex program
 *   Q <vref> <36 combiner words>                                a combiner program,
 *       vref = c (the CPU-vertex path's shader) or <fixed>/<hash hex>/<nslots> (a V line)
 * Keys are only register-combiner and vertex-program state the game set: no paths,
 * names or hardware details.
 *
 * Two lists are read at start-up:
 *   shader_keys.txt   the starter list shipped with the game, next to the shaders
 *                     (native/installer/shader_keys.txt, grown by scripts/merge_shader_keys.py)
 *   RECOMP_GL_SHADER_PREWARM   this PC's own list (data/cache/hitz_prewarm.txt): every
 *                     key the game builds here is appended to it as it is built.
 * Every key of this PC that the starter list does not have is written into the log at
 * start-up as "[SHADER-KEY] HZK1 <key>", and a key built for the first time during play is
 * logged the same way at once. Logs sent with reports therefore carry the player's whole
 * collection, and merge_shader_keys.py folds them into the next release's list.
 *
 * Building: all listed keys are queued (vertex programs first) and built in the background
 * while the game runs, a few at a time on the driver's compiler threads
 * (KHR/ARB_parallel_shader_compile), so the game's own first shaders never wait behind a
 * long queue. sk_poll() runs every flip: it collects finished builds without waiting and
 * starts the next ones. A shader the game needs before its turn is built there and then,
 * as before. On drivers without parallel compile the queue is built a few per flip.
 *
 * Older per-PC files (JOJO item 6) used "P <index>" lines that point at V lines by
 * position; they are converted and the file is rewritten in the format above. */
static FILE *prewarm_out;static int prewarm_replaying;
#define SK_LINE_MAX 8192
#define SK_LOG_MAX 3000
#define SK_IN_FLIGHT 4
static uint64_t *sk_known;static unsigned sk_known_cap,sk_known_n;   /* starter-list key hashes (open addressing) */
static unsigned sk_logged,sk_extra;
static uint64_t sk_hash(const char *s){uint64_t h=1469598103934665603ull;for(;*s&&*s!='\n'&&*s!='\r';s++)h=(h^(unsigned char)*s)*1099511628211ull;return h?h:1;}
static int sk_set_has(uint64_t *set,unsigned cap,uint64_t h){if(!cap)return 0;for(unsigned i=(unsigned)h&(cap-1);set[i];i=(i+1)&(cap-1))if(set[i]==h)return 1;return 0;}
static int sk_set_add(uint64_t **set,unsigned *cap,unsigned *n,uint64_t h){   /* 1 if newly added */
    if(sk_set_has(*set,*cap,h))return 0;
    if((*n+1)*2>*cap){unsigned c=*cap?*cap*2:4096;uint64_t *m=calloc(c,sizeof *m);if(!m)return 0;
        for(unsigned i=0;i<*cap;i++)if((*set)[i]){unsigned j=(unsigned)(*set)[i]&(c-1);while(m[j])j=(j+1)&(c-1);m[j]=(*set)[i];}
        free(*set);*set=m;*cap=c;}
    unsigned j=(unsigned)h&(*cap-1);while((*set)[j])j=(j+1)&(*cap-1);(*set)[j]=h;(*n)++;return 1;
}
static int sk_line_vs(const Nv2aGpuVs *e,char *out,size_t cap){
    int n=snprintf(out,cap,"V %u %u %u %u",e->fixed_function,e->hash,e->nslots,e->input_mask);
    for(uint32_t i=0;i<e->nslots&&n>0&&(size_t)n<cap;i++)for(int j=0;j<4;j++)n+=snprintf(out+n,cap-(size_t)n," %x",e->prog[i][j]);
    return n>0&&(size_t)n<cap;
}
static int sk_line_prog(const uint32_t *key,GLuint vs,char *out,size_t cap){
    int n;
    if(vs==vertex_shader)n=snprintf(out,cap,"Q c");
    else{const GlVertexProgram *v=NULL;for(unsigned i=0;i<vertex_program_count;i++)if(vertex_programs[i].shader==vs){v=&vertex_programs[i];break;}
        if(!v)return 0;n=snprintf(out,cap,"Q %u/%x/%u",v->fixed,v->fixed?0u:v->hash,v->fixed?0u:v->nslots);}
    for(int i=0;i<36&&n>0&&(size_t)n<cap;i++)n+=snprintf(out+n,cap-(size_t)n," %x",key[i]);
    return n>0&&(size_t)n<cap;
}
/* A key this PC built: into its own list, and into the log if the starter list lacks it. */
static void sk_record(const char *line){
    if(prewarm_out){fputs(line,prewarm_out);fputc('\n',prewarm_out);fflush(prewarm_out);}
    if(!sk_set_has(sk_known,sk_known_cap,sk_hash(line))){sk_extra++;if(sk_logged<SK_LOG_MAX){fprintf(stderr,"[SHADER-KEY] HZK1 %s\n",line);sk_logged++;}}
}
static void prewarm_note_vs(const Nv2aGpuVs *e){
    static char line[SK_LINE_MAX];
    if(prewarm_replaying||!sk_line_vs(e,line,sizeof line))return;sk_record(line);}
static void prewarm_note_program(const uint32_t *key,GLuint vs){
    char line[512];
    if(prewarm_replaying||!sk_line_prog(key,vs,line,sizeof line))return;sk_record(line);}

/* ---- the key lists, as text ------------------------------------------------------- */
typedef struct { char **line; unsigned n, cap; } SkLines;
static void sk_push(SkLines *k,const char *s){
    if(k->n==k->cap){unsigned c=k->cap?k->cap*2:256;char **m=realloc(k->line,c*sizeof *m);if(!m)return;k->line=m;k->cap=c;}
    char *d=strdup(s);if(d)k->line[k->n++]=d;}
static void sk_free(SkLines *k){for(unsigned i=0;i<k->n;i++)free(k->line[i]);free(k->line);k->line=NULL;k->n=k->cap=0;}
/* One line of a list, normalised to single spaces; old "P <index>" lines are converted to Q
 * with the vref of that file's <index>th V line. Returns 'V', 'Q' or 0. */
static int sk_parse_line(char *s,char *out,size_t cap,SkLines *vrefs){
    char *tok[1200];int nt=0;
    for(char *p=strtok(s," \t\r");p&&nt<1200;p=strtok(NULL," \t\r"))tok[nt++]=p;
    if(nt<1)return 0;
    size_t n=0;
    if(!strcmp(tok[0],"V")&&nt>=5){
        unsigned fixed=(unsigned)strtoul(tok[1],NULL,10),nslots=(unsigned)strtoul(tok[3],NULL,10);
        if(nslots>NV2A_VSH_SLOTS_MAX||nt!=5+4*(int)nslots)return 0;
        for(int i=0;i<nt&&n<cap;i++)n+=(size_t)snprintf(out+n,cap-n,"%s%s",i?" ":"",tok[i]);
        if(vrefs){char ref[64];snprintf(ref,sizeof ref,"%u/%x/%u",fixed,fixed?0u:(unsigned)strtoul(tok[2],NULL,10),fixed?0u:nslots);sk_push(vrefs,ref);}
        return n<cap?'V':0;
    }
    if((!strcmp(tok[0],"Q")||!strcmp(tok[0],"P"))&&nt==38){
        const char *ref=tok[1];
        if(tok[0][0]=='P'){long vi=strtol(tok[1],NULL,10);ref=vi<0?"c":(vrefs&&vi<(long)vrefs->n?vrefs->line[vi]:NULL);if(!ref)return 0;}
        n=(size_t)snprintf(out,cap,"Q %s",ref);
        for(int i=2;i<nt&&n<cap;i++)n+=(size_t)snprintf(out+n,cap-n," %s",tok[i]);
        return n<cap?'Q':0;
    }
    return 0;
}
/* Splits a list into its V and Q keys; `starter` also fills the known set. */
static void sk_read_list(char *text,int starter,SkLines *vq,SkLines *qq){
    static char line[SK_LINE_MAX];SkLines vrefs={0};
    for(char *s=text;s&&*s;){
        char *eol=strchr(s,'\n');if(eol)*eol=0;
        int kind=sk_parse_line(s,line,sizeof line,&vrefs);
        if(kind){if(starter)sk_set_add(&sk_known,&sk_known_cap,&sk_known_n,sk_hash(line));sk_push(kind=='V'?vq:qq,line);}
        s=eol?eol+1:NULL;
    }
    sk_free(&vrefs);
}
static char *sk_read_file(const char *path){
    FILE *f=fopen(path,"rb");if(!f)return NULL;
    fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
    char *t=n>=0?malloc((size_t)n+1):NULL;
    if(t&&fread(t,1,(size_t)n,f)!=(size_t)n){free(t);t=NULL;}
    if(t)t[n]=0;fclose(f);return t;
}

/* ---- building ------------------------------------------------------------------- */
static SkLines sk_queue;static unsigned sk_next,sk_built_v,sk_built_q;
static int sk_parallel;static Uint64 sk_started;static int sk_done_logged;
/* The "Preparing Shaders" screen (gl_overlay.inc build_screen), as on Windows. hitz_prebuilt.txt, beside this
 * PC's list, holds the hashes of every key of a prebuild that ran to the end; starter-list keys in neither file
 * mean a first start (or the first after a release grew shader_keys.txt). */
static unsigned sk_missing,sk_total,sk_pending;static int sk_hurry;static char sk_prebuilt[4096];
static void sk_write_prebuilt(void){
    FILE *f;if(!sk_prebuilt[0]||(f=fopen(sk_prebuilt,"w"))==NULL)return;
    fputs("# HZP1 shader prebuild finished for these keys (hashes)\n",f);
    for(unsigned i=0;i<sk_queue.n;i++)fprintf(f,"%016llx\n",(unsigned long long)sk_hash(sk_queue.line[i]));
    fclose(f);
}
/* 1 while the prebuild runs; *done of *total keys finished. */
static int sk_progress(int *done,int *total){
    int d=(int)sk_next-(int)sk_pending;if(d<0)d=0;if(d>(int)sk_total)d=(int)sk_total;
    *done=sk_done_logged?(int)sk_total:d;*total=(int)sk_total;return !sk_done_logged;
}
static int sk_first_start(void){return sk_missing>=10&&!sk_done_logged;}
/* Starts the build of one key (sk_defer: no waiting for the result). */
static void sk_apply(char *line){
    static Nv2aGpuVs e;char *p,*q;
    if(line[0]=='V'){
        memset(&e,0,sizeof e);p=line+1;
        e.fixed_function=(uint32_t)strtoul(p,&q,10);p=q;e.hash=(uint32_t)strtoul(p,&q,10);p=q;
        e.nslots=(uint32_t)strtoul(p,&q,10);p=q;e.input_mask=(uint32_t)strtoul(p,&q,10);p=q;
        if(e.nslots>NV2A_VSH_SLOTS_MAX)return;
        for(uint32_t i=0;i<e.nslots;i++)for(int j=0;j<4;j++){e.prog[i][j]=(uint32_t)strtoul(p,&q,16);if(q==p)return;p=q;}
        unsigned before=vertex_program_count;gpu_vertex_shader(&e);if(vertex_program_count>before)sk_built_v++;
        return;
    }
    GLuint vs=0;p=line+2;
    if(*p=='c'){vs=vertex_shader;p++;}
    else{unsigned fx=(unsigned)strtoul(p,&q,10);if(*q!='/')return;p=q+1;uint32_t h=(uint32_t)strtoul(p,&q,16);if(*q!='/')return;p=q+1;unsigned ns=(unsigned)strtoul(p,&q,10);p=q;
        for(unsigned i=0;i<vertex_program_count;i++){const GlVertexProgram *v=&vertex_programs[i];
            if(v->fixed==fx&&(fx||(v->hash==h&&v->nslots==ns))){vs=v->shader;break;}}}
    if(!vs)return;
    uint32_t k[36];for(int i=0;i<36;i++){k[i]=(uint32_t)strtoul(p,&q,16);if(q==p)return;p=q;}
    Nv2aCombiner rc;memset(&rc,0,sizeof(rc));rc.control=k[0];rc.stage_program=k[1];rc.final0=k[2];rc.final1=k[3];
    for(int i=0;i<8;i++){rc.color_icw[i]=k[4+4*i];rc.alpha_icw[i]=k[5+4*i];rc.color_ocw[i]=k[6+4*i];rc.alpha_ocw[i]=k[7+4*i];}
    const ShaderProgram *keep=active_program;
    unsigned before=program_count;select_program(&rc,vs);if(program_count>before)sk_built_q++;
    active_program=(ShaderProgram *)keep;
}
/* Builds started by sk_apply finish on the driver's threads; a shader the game needs before
 * then is waited for on its own (vertex_program_finish, program_finish via select_program). */
void vertex_program_finish(GlVertexProgram *v){
    GLint ok=1;v->pending=0;if(!v->shader)return;
    glGetShaderiv(v->shader,GL_COMPILE_STATUS,&ok);
    if(!ok){char log[8192];glGetShaderInfoLog(v->shader,sizeof(log),NULL,log);
        fprintf(stderr,"[GL-GPUVS] prebuilt vertex program %u failed, CPU fallback: %s\n",(unsigned)(v-vertex_programs),log);v->shader=0;}
}
static void sk_poll(void){
    if(sk_done_logged)return;
    unsigned pending=0;
    for(unsigned i=0;i<vertex_program_count;i++){GlVertexProgram *v=&vertex_programs[i];if(!v->pending)continue;
        GLint done=1;if(sk_parallel)glGetShaderiv(v->shader,GL_COMPLETION_STATUS_KHR,&done);
        if(done)vertex_program_finish(v);else pending++;}
    for(unsigned i=0;i<program_count;i++){ShaderProgram *p=&programs[i];if(!p->pending)continue;
        GLint done=1;if(sk_parallel)glGetProgramiv(p->id,GL_COMPLETION_STATUS_KHR,&done);
        if(done){GLuint keep=program;program_finish(p);if(keep!=program){program=keep;glUseProgram(keep);}}else pending++;}
    /* Top up: a few builds in flight (with parallel compile), or a couple per flip (without). */
    unsigned in_flight=sk_hurry?SK_IN_FLIGHT*4:SK_IN_FLIGHT;   /* the screen is up: keep every compiler thread busy */
    unsigned start=sk_parallel?(pending<in_flight?in_flight-pending:0):(sk_hurry?8:2);
    sk_pending=pending;
    if(start&&sk_next<sk_queue.n){
        prewarm_replaying=1;sk_defer=sk_parallel;
        while(start--&&sk_next<sk_queue.n){sk_apply(sk_queue.line[sk_next++]);if(sk_parallel)sk_pending++;}
        sk_defer=0;prewarm_replaying=0;
        if(!sk_parallel)for(unsigned i=0;i<program_count;i++)program_finish(&programs[i]);
        pending=1;
    }
    if(!pending&&sk_next>=sk_queue.n){
        sk_done_logged=1;
        fprintf(stderr,"[GL] shader prebuild: %u vertex + %u combiner programs built, done %.1f s after start-up\n",
            sk_built_v,sk_built_q,(SDL_GetPerformanceCounter()-sk_started)/(double)SDL_GetPerformanceFrequency());
        sk_pending=0;sk_write_prebuilt();
        sk_free(&sk_queue);
    }
}
static void prewarm_load(void){
    const char *path=getenv("RECOMP_GL_SHADER_PREWARM");
    sk_started=SDL_GetPerformanceCounter();
    if(epoxy_has_gl_extension("GL_KHR_parallel_shader_compile")){glMaxShaderCompilerThreadsKHR(0xFFFFFFFFu);sk_parallel=1;}
    else if(epoxy_has_gl_extension("GL_ARB_parallel_shader_compile")){glMaxShaderCompilerThreadsARB(0xFFFFFFFFu);sk_parallel=1;}
    SkLines sv={0},sq={0},mv={0},mq={0};
    char *starter=read_shader_file("shader_keys.txt");
    if(starter){sk_read_list(starter,1,&sv,&sq);free(starter);}
    if(path&&*path){char *text=sk_read_file(path);if(text){sk_read_list(text,0,&mv,&mq);free(text);}}
    /* Queue: vertex programs before the combiner programs that use them; duplicates dropped. */
    uint64_t *seen=NULL;unsigned seen_cap=0,seen_n=0;
    SkLines *order[4]={&sv,&mv,&sq,&mq};
    for(int l=0;l<4;l++)for(unsigned i=0;i<order[l]->n;i++)
        if(sk_set_add(&seen,&seen_cap,&seen_n,sk_hash(order[l]->line[i])))sk_push(&sk_queue,order[l]->line[i]);
    free(seen);
    sk_total=sk_queue.n;
    if(path&&*path){   /* first start? starter keys neither in this PC's list nor in a finished prebuild */
        const char *sl=strrchr(path,'/');size_t dl=sl?(size_t)(sl-path)+1:0;
        if(dl+32<sizeof sk_prebuilt){memcpy(sk_prebuilt,path,dl);strcpy(sk_prebuilt+dl,"hitz_prebuilt.txt");}
        uint64_t *mine=NULL;unsigned mc=0,mn=0;
        for(unsigned i=0;i<mv.n;i++)sk_set_add(&mine,&mc,&mn,sk_hash(mv.line[i]));
        for(unsigned i=0;i<mq.n;i++)sk_set_add(&mine,&mc,&mn,sk_hash(mq.line[i]));
        char *pb=sk_prebuilt[0]?sk_read_file(sk_prebuilt):NULL;
        for(char *s=pb;s&&*s;){char *e;unsigned long long h=strtoull(s,&e,16);if(e!=s&&h)sk_set_add(&mine,&mc,&mn,(uint64_t)h);
            s=strchr(e,'\n');if(s)s++;}
        free(pb);
        for(unsigned i=0;i<sv.n;i++)if(!sk_set_has(mine,mc,sk_hash(sv.line[i])))sk_missing++;
        for(unsigned i=0;i<sq.n;i++)if(!sk_set_has(mine,mc,sk_hash(sq.line[i])))sk_missing++;
        free(mine);
    }
    fprintf(stderr,"[GL] shader prebuild: %u keys from shader_keys.txt, %u from this PC, %u to build in the background%s, %u never built here\n",
        sk_known_n,mv.n+mq.n,sk_queue.n,sk_parallel?" (driver compiler threads)":"",sk_missing);
    /* This PC's list, rewritten in the current format (duplicates dropped); what the starter list lacks goes to the log. */
    if(path&&*path&&(prewarm_out=fopen(path,"w"))!=NULL){
        seen=NULL;seen_cap=seen_n=0;SkLines *mine[2]={&mv,&mq};
        for(int l=0;l<2;l++)for(unsigned i=0;i<mine[l]->n;i++)
            if(sk_set_add(&seen,&seen_cap,&seen_n,sk_hash(mine[l]->line[i])))sk_record(mine[l]->line[i]);
        free(seen);
    }
    fprintf(stderr,"[SHADER-KEYS] %u shader%s built on this PC that shader_keys.txt does not have (%u in this log)\n",
        sk_extra,sk_extra==1?"":"s",sk_logged);
    sk_free(&sv);sk_free(&sq);sk_free(&mv);sk_free(&mq);
    sk_poll();
}
