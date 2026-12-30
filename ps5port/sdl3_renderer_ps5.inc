/* Software-frame presenter for the PS5 SDL3 shim.
 *
 * psxrecomp's software rasterizer owns the PS1 image.  This presenter only
 * uploads the active ARGB rectangle and draws one textured triangle per SDL
 * texture.  There are deliberately no backbuffer reads, glFinish calls or
 * framebuffer copies in this path.
 */
struct SDL_Renderer
{
    SDL_Window *win;
    int w, h;
    int logical_w, logical_h;
    SDL_RendererLogicalPresentation logical_mode;
    float scale_x, scale_y;
    SDL_Rect viewport;
    bool viewport_set;
    Uint8 clear_r, clear_g, clear_b, clear_a;
    GLuint program, vao;
    GLint u_uv, u_tex;
    bool gl_ready;
    uint64_t prof_start, frames, uploads, upload_ns, draw_ns, swap_ns;
};

struct HercTex
{
    int w, h, pitch;
    SDL_PixelFormat format;
    SDL_TextureAccess access;
    SDL_ScaleMode scale_mode;
    SDL_BlendMode blend_mode;
    GLuint gl_tex;
    uint32_t *pixels;
};

static bool presenter_current(SDL_Renderer *r)
{
    if (!r || !r->win) return false;
    if (!SDL_GL_CreateContext(r->win)) return false;
    int ow = 0, oh = 0;
    SDL_GL_GetDrawableSize(r->win, &ow, &oh);
    r->w = ow; r->h = oh;
    return true;
}

static GLuint presenter_shader(SDL_Renderer *r, GLenum type, const char *source)
{
    (void)r;
    GLuint sh = glCreateShader(type);
    if (!sh) return 0;
    glShaderSource(sh, 1, &source, NULL);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024]; GLsizei n = 0;
        glGetShaderInfoLog(sh, (GLsizei)sizeof log, &n, log);
        PS5_LOG("presenter shader compile failed: %s", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static bool presenter_init_gl(SDL_Renderer *r)
{
    if (r->gl_ready) return true;
    static const char *vs_source =
        "#version 330 core\n"
        "uniform vec4 u_uv;\n"
        "out vec2 v_uv;\n"
        "void main() {\n"
        "  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0,\n"
        "                gl_VertexID == 2 ? 3.0 : -1.0);\n"
        "  vec2 t = vec2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);\n"
        "  v_uv = u_uv.xy + t * u_uv.zw;\n"
        "  gl_Position = vec4(p, 0.0, 1.0);\n"
        "}\n";
    static const char *fs_source =
        "#version 330 core\n"
        "uniform sampler2D u_tex;\n"
        "in vec2 v_uv;\n"
        "out vec4 out_color;\n"
        "void main() { out_color = texture(u_tex, v_uv); }\n";
    GLuint vs = presenter_shader(r, GL_VERTEX_SHADER, vs_source);
    GLuint fs = presenter_shader(r, GL_FRAGMENT_SHADER, fs_source);
    if (!vs || !fs) { if (vs) glDeleteShader(vs); if (fs) glDeleteShader(fs); return false; }
    r->program = glCreateProgram();
    glAttachShader(r->program, vs);
    glAttachShader(r->program, fs);
    glLinkProgram(r->program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(r->program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024]; GLsizei n = 0;
        glGetProgramInfoLog(r->program, (GLsizei)sizeof log, &n, log);
        PS5_LOG("presenter program link failed: %s", log);
        return false;
    }
    r->u_uv = glGetUniformLocation(r->program, "u_uv");
    r->u_tex = glGetUniformLocation(r->program, "u_tex");
    glGenVertexArrays(1, &r->vao);
    glUseProgram(r->program);
    glUniform1i(r->u_tex, 0);
    r->gl_ready = true;
    PS5_LOG("software presenter ready: one upload + one draw, no readback");
    return true;
}

static void presenter_output(SDL_Renderer *r, int *ow, int *oh)
{
    int w = r && r->win ? r->win->draw_w : 0;
    int h = r && r->win ? r->win->draw_h : 0;
    if (w <= 0) w = r && r->w > 0 ? r->w : 1920;
    if (h <= 0) h = r && r->h > 0 ? r->h : 1080;
    if (ow) *ow = w;
    if (oh) *oh = h;
}

static void presenter_target(SDL_Renderer *r)
{
    int ow = 0, oh = 0;
    presenter_output(r, &ow, &oh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glViewport(0, 0, ow, oh);
}

SDL_Renderer * SDLCALL SDL_CreateRenderer(SDL_Window *w, const char *name)
{
    (void)name;
    if (!w) { SDL_SetError("renderer needs a window"); return NULL; }
    SDL_Renderer *r = (SDL_Renderer *)calloc(1, sizeof *r);
    if (!r) return NULL;
    r->win = w;
    r->logical_mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    r->scale_x = r->scale_y = 1.0f;
    r->clear_a = 255;
    if (!presenter_current(r)) {
        PS5_LOG("software presenter could not create GL context: %s", SDL_GetError());
        free(r);
        return NULL;
    }
    return r;
}

void SDLCALL SDL_DestroyRenderer(SDL_Renderer *r)
{
    if (!r) return;
    if (r->vao) glDeleteVertexArrays(1, &r->vao);
    if (r->program) glDeleteProgram(r->program);
    free(r);
}

SDL_Texture * SDLCALL SDL_CreateTexture(SDL_Renderer *r, SDL_PixelFormat f, SDL_TextureAccess a, int w, int h)
{
    (void)r;
    if (w <= 0 || h <= 0) { SDL_SetError("invalid texture size %dx%d", w, h); return NULL; }
    struct HercTex *t = (struct HercTex *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->w = w; t->h = h; t->pitch = w * 4;
    t->format = f; t->access = a;
    t->scale_mode = SDL_SCALEMODE_LINEAR;
    t->blend_mode = SDL_BLENDMODE_NONE;
    t->pixels = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!t->pixels) { free(t); return NULL; }
    return (SDL_Texture *)t;
}

void SDLCALL SDL_DestroyTexture(SDL_Texture *texture)
{
    struct HercTex *t = (struct HercTex *)texture;
    if (!t) return;
    if (t->gl_tex) glDeleteTextures(1, &t->gl_tex);
    free(t->pixels);
    free(t);
}

bool SDLCALL SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch)
{
    struct HercTex *t = (struct HercTex *)texture;
    if (!t || !t->pixels || !pixels) return SDL_SetError("invalid SDL_UpdateTexture arguments");
    SDL_Rect full = { 0, 0, t->w, t->h };
    const SDL_Rect *rp = rect ? rect : &full;
    if (rp->x < 0 || rp->y < 0 || rp->w < 0 || rp->h < 0 ||
        rp->x + rp->w > t->w || rp->y + rp->h > t->h)
        return SDL_SetError("SDL_UpdateTexture rectangle outside texture");
    const uint8_t *src = (const uint8_t *)pixels;
    for (int y = 0; y < rp->h; y++) {
        memcpy((uint8_t *)t->pixels + (size_t)(rp->y + y) * (size_t)t->pitch + (size_t)rp->x * 4,
               src + (size_t)y * (size_t)pitch, (size_t)rp->w * 4);
    }
    return true;
}

bool SDLCALL SDL_LockTexture(SDL_Texture *texture, const SDL_Rect *rect, void **pixels, int *pitch)
{
    struct HercTex *t = (struct HercTex *)texture;
    if (!t || !t->pixels) return false;
    SDL_Rect full = { 0, 0, t->w, t->h };
    const SDL_Rect *rp = rect ? rect : &full;
    if (rp->x < 0 || rp->y < 0 || rp->x + rp->w > t->w || rp->y + rp->h > t->h)
        return false;
    if (pixels) *pixels = (uint8_t *)t->pixels + (size_t)rp->y * (size_t)t->pitch + (size_t)rp->x * 4;
    if (pitch) *pitch = t->pitch;
    return true;
}

bool SDLCALL SDL_LockTextureToSurface(SDL_Texture *texture, const SDL_Rect *rect, SDL_Surface **surface)
{
    struct HercTex *t = (struct HercTex *)texture;
    if (!t || !surface) return false;
    void *pixels = NULL; int pitch = 0;
    if (!SDL_LockTexture(texture, rect, &pixels, &pitch)) return false;
    SDL_Rect full = { 0, 0, t->w, t->h };
    const SDL_Rect *rp = rect ? rect : &full;
    *surface = SDL_CreateSurfaceFrom(rp->w, rp->h, t->format, pixels, pitch);
    return *surface != NULL;
}

void SDLCALL SDL_UnlockTexture(SDL_Texture *texture) { (void)texture; }

bool SDLCALL SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca)
{
    if (!r) return false;
    r->clear_r = cr; r->clear_g = cg; r->clear_b = cb; r->clear_a = ca;
    return true;
}
bool SDLCALL SDL_SetRenderDrawBlendMode(SDL_Renderer *r, SDL_BlendMode m) { (void)r; (void)m; return true; }

bool SDLCALL SDL_RenderClear(SDL_Renderer *r)
{
    if (!presenter_current(r)) return false;
    presenter_target(r);
    glClearColor(r->clear_r / 255.0f, r->clear_g / 255.0f,
                 r->clear_b / 255.0f, r->clear_a / 255.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    return true;
}

bool SDLCALL SDL_RenderFillRect(SDL_Renderer *r, const SDL_FRect *rect) { (void)r; (void)rect; return true; }
bool SDLCALL SDL_RenderRect(SDL_Renderer *r, const SDL_FRect *rect) { (void)r; (void)rect; return true; }
bool SDLCALL SDL_RenderLine(SDL_Renderer *r, float x1, float y1, float x2, float y2) { (void)r; (void)x1; (void)y1; (void)x2; (void)y2; return true; }
bool SDLCALL SDL_RenderPoint(SDL_Renderer *r, float x, float y) { (void)r; (void)x; (void)y; return true; }

bool SDLCALL SDL_RenderTexture(SDL_Renderer *r, SDL_Texture *texture, const SDL_FRect *src, const SDL_FRect *dst)
{
    struct HercTex *t = (struct HercTex *)texture;
    if (!r || !t || !t->pixels) return false;
    uint64_t draw_start = mono_ns();
    if (!presenter_current(r) || !presenter_init_gl(r)) return false;
    presenter_target(r);

    int ow = 0, oh = 0;
    presenter_output(r, &ow, &oh);
    int lw = r->logical_w > 0 ? r->logical_w : ow;
    int lh = r->logical_h > 0 ? r->logical_h : oh;
    float base_x = 0.0f, base_y = 0.0f;
    float sx = (float)ow / (float)lw, sy = (float)oh / (float)lh;
    if (r->logical_w > 0 && r->logical_h > 0 &&
        r->logical_mode != SDL_LOGICAL_PRESENTATION_DISABLED &&
        r->logical_mode != SDL_LOGICAL_PRESENTATION_STRETCH) {
        float scale = (r->logical_mode == SDL_LOGICAL_PRESENTATION_OVERSCAN)
            ? fmaxf(sx, sy) : fminf(sx, sy);
        if (r->logical_mode == SDL_LOGICAL_PRESENTATION_INTEGER_SCALE && scale > 1.0f)
            scale = floorf(scale);
        sx = sy = scale;
        base_x = ((float)ow - (float)lw * scale) * 0.5f;
        base_y = ((float)oh - (float)lh * scale) * 0.5f;
    }

    SDL_FRect df = { 0.0f, 0.0f, (float)lw, (float)lh };
    if (dst) df = *dst;
    df.x = df.x * r->scale_x;
    df.y = df.y * r->scale_y;
    df.w = df.w * r->scale_x;
    df.h = df.h * r->scale_y;
    int vx = (int)lroundf(base_x + df.x * sx);
    int vy_top = (int)lroundf(base_y + df.y * sy);
    int vw = (int)lroundf(df.w * sx);
    int vh = (int)lroundf(df.h * sy);
    if (vw < 1) vw = 1;
    if (vh < 1) vh = 1;
    int vy = oh - (vy_top + vh);

    int tx = 0, ty = 0, tw = t->w, th = t->h;
    if (src) {
        tx = (int)src->x; ty = (int)src->y;
        tw = (int)src->w; th = (int)src->h;
    }
    if (tx < 0) { tw += tx; tx = 0; }
    if (ty < 0) { th += ty; ty = 0; }
    if (tx + tw > t->w) tw = t->w - tx;
    if (ty + th > t->h) th = t->h - ty;
    if (tw <= 0 || th <= 0) return true;

    uint64_t upload_start = mono_ns();
    if (!t->gl_tex) {
        glGenTextures(1, &t->gl_tex);
        glBindTexture(GL_TEXTURE_2D, t->gl_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t->w, t->h, 0,
                     GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    } else {
        glBindTexture(GL_TEXTURE_2D, t->gl_tex);
    }
    GLint filter = t->scale_mode == SDL_SCALEMODE_NEAREST ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, t->w);
    glTexSubImage2D(GL_TEXTURE_2D, 0, tx, ty, tw, th, GL_BGRA, GL_UNSIGNED_BYTE,
                    t->pixels + (size_t)ty * (size_t)t->w + (size_t)tx);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    r->uploads++;
    r->upload_ns += mono_ns() - upload_start;

    glViewport(vx, vy, vw, vh);
    glUseProgram(r->program);
    glUniform4f(r->u_uv,
                (float)tx / (float)t->w, (float)ty / (float)t->h,
                (float)tw / (float)t->w, (float)th / (float)t->h);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t->gl_tex);
    glBindVertexArray(r->vao);
    if (t->blend_mode != SDL_BLENDMODE_NONE) {
        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glDisable(GL_BLEND);
    }
    glDrawArrays(GL_TRIANGLES, 0, 3);
    r->draw_ns += mono_ns() - draw_start;
    return true;
}

bool SDLCALL SDL_RenderTextureRotated(SDL_Renderer *r, SDL_Texture *t, const SDL_FRect *s, const SDL_FRect *d, double a, const SDL_FPoint *c, SDL_FlipMode flip)
{ (void)a; (void)c; (void)flip; return SDL_RenderTexture(r, t, s, d); }
bool SDLCALL SDL_RenderTextureTiled(SDL_Renderer *r, SDL_Texture *t, const SDL_FRect *s, float scale, const SDL_FRect *d)
{ (void)scale; return SDL_RenderTexture(r, t, s, d); }

bool SDLCALL SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *s, const SDL_Rect *d)
{
    SDL_FRect sf, df;
    const SDL_FRect *sp = NULL, *dp = NULL;
    if (s) { sf.x = s->x; sf.y = s->y; sf.w = s->w; sf.h = s->h; sp = &sf; }
    if (d) { df.x = d->x; df.y = d->y; df.w = d->w; df.h = d->h; dp = &df; }
    return SDL_RenderTexture(r, t, sp, dp);
}
bool SDLCALL SDL_RenderCopyEx(SDL_Renderer *r, SDL_Texture *t, const SDL_Rect *s, const SDL_Rect *d, double a, const SDL_Point *c, SDL_FlipMode f)
{ (void)a; (void)c; (void)f; return SDL_RenderCopy(r, t, s, d); }

static void presenter_screenshot_if_requested(SDL_Renderer *r)
{
    static unsigned check_tick;
    if ((++check_tick % 15u) != 0u) return;
    char marker_path[1024];
    if (!herc_data_path("present_shot", marker_path, sizeof marker_path)) return;
    FILE *marker = fopen(marker_path, "rb");
    if (!marker) {
        snprintf(marker_path, sizeof marker_path, "/app0/present_shot");
        marker = fopen(marker_path, "rb");
    }
    if (!marker) return;
    fclose(marker);
    int ow = 0, oh = 0;
    presenter_output(r, &ow, &oh);
    if (ow <= 0 || oh <= 0 || (int64_t)ow * oh > 16384 * 8192) { remove(marker_path); return; }
    uint8_t *pixels = (uint8_t *)malloc((size_t)ow * (size_t)oh * 3u);
    if (!pixels) { remove(marker_path); return; }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, ow, oh, GL_RGB, GL_UNSIGNED_BYTE, pixels);
    char out_path[1024];
    if (!herc_data_path("ps5_present.ppm", out_path, sizeof out_path))
        snprintf(out_path, sizeof out_path, "/app0/ps5_present.ppm");
    FILE *out = fopen(out_path, "wb");
    int ok = 0;
    if (out) {
        ok = fprintf(out, "P6\n%d %d\n255\n", ow, oh) > 0;
        for (int y = oh - 1; y >= 0; y--)
            if (fwrite(pixels + (size_t)y * (size_t)ow * 3u, 3u, (size_t)ow, out) != (size_t)ow) ok = 0;
        if (fclose(out) != 0) ok = 0;
    }
    herc_tel_event("capture", "kind=sdl_gl_present ok=%d path=%s w=%d h=%d source=egl_gl_final",
                   ok, out_path, ow, oh);
    if (out) PS5_LOG("captured %s (%dx%d, one-shot diagnostic)", out_path, ow, oh);
    free(pixels);
    remove(marker_path);
}

bool SDLCALL SDL_RenderPresent(SDL_Renderer *r)
{
    if (!r || !r->win) return false;
    presenter_screenshot_if_requested(r);
    uint64_t start = mono_ns();
    bool ok = SDL_GL_SwapWindow(r->win);
    uint64_t now = mono_ns();
    r->swap_ns += now - start;
    r->frames++;
    if (!r->prof_start) r->prof_start = now;
    if (now - r->prof_start >= 2000000000ull) {
        double sec = (double)(now - r->prof_start) / 1e9;
        PS5_LOG("present %.1f fps | upload %.2f ms | draw+upload %.2f ms | swap %.2f ms",
                (double)r->frames / sec,
                r->uploads ? (double)r->upload_ns / 1e6 / (double)r->uploads : 0.0,
                r->frames ? (double)r->draw_ns / 1e6 / (double)r->frames : 0.0,
                r->frames ? (double)r->swap_ns / 1e6 / (double)r->frames : 0.0);
        r->prof_start = now;
        r->frames = r->uploads = r->upload_ns = r->draw_ns = r->swap_ns = 0;
    }
    return ok;
}

SDL_Surface * SDLCALL SDL_RenderReadPixels(SDL_Renderer *r, const SDL_Rect *rect) { (void)r; (void)rect; return NULL; }
bool SDLCALL SDL_SetRenderVSync(SDL_Renderer *r, int v) { (void)r; return SDL_GL_SetSwapInterval(v); }
bool SDLCALL SDL_SetRenderLogicalPresentation(SDL_Renderer *r, int w, int h, SDL_RendererLogicalPresentation m)
{
    if (!r) return false;
    r->logical_w = w; r->logical_h = h; r->logical_mode = m;
    return true;
}
bool SDLCALL SDL_GetRenderLogicalPresentation(SDL_Renderer *r, int *w, int *h, SDL_RendererLogicalPresentation *m)
{
    if (!r) return false;
    if (w) *w = r->logical_w;
    if (h) *h = r->logical_h;
    if (m) *m = r->logical_mode;
    return true;
}
bool SDLCALL SDL_SetRenderLogicalSize(SDL_Renderer *r, int w, int h)
{ return SDL_SetRenderLogicalPresentation(r, w, h, SDL_LOGICAL_PRESENTATION_LETTERBOX); }
bool SDLCALL SDL_GetRenderLogicalSize(SDL_Renderer *r, int *w, int *h)
{ if (w) *w = r ? r->logical_w : 0; if (h) *h = r ? r->logical_h : 0; return true; }
bool SDLCALL SDL_SetRenderScale(SDL_Renderer *r, float sx, float sy)
{ if (!r) return false; r->scale_x = sx; r->scale_y = sy; return true; }
bool SDLCALL SDL_GetRenderScale(SDL_Renderer *r, float *sx, float *sy)
{ if (sx) *sx = r ? r->scale_x : 1.0f; if (sy) *sy = r ? r->scale_y : 1.0f; return true; }
bool SDLCALL SDL_SetRenderViewport(SDL_Renderer *r, const SDL_Rect *rect)
{ if (!r) return false; r->viewport_set = rect != NULL; if (rect) r->viewport = *rect; return true; }
bool SDLCALL SDL_GetRenderViewport(SDL_Renderer *r, SDL_Rect *rect)
{ if (rect) { if (r && r->viewport_set) *rect = r->viewport; else memset(rect, 0, sizeof *rect); } return true; }
bool SDLCALL SDL_SetRenderClipRect(SDL_Renderer *r, const SDL_Rect *rect) { (void)r; (void)rect; return true; }
bool SDLCALL SDL_GetRenderOutputSize(SDL_Renderer *r, int *w, int *h) { presenter_output(r, w, h); return true; }
bool SDLCALL SDL_GetRendererOutputSize(SDL_Renderer *r, int *w, int *h) { return SDL_GetRenderOutputSize(r, w, h); }
bool SDLCALL SDL_GetCurrentRenderOutputSize(SDL_Renderer *r, int *w, int *h) { return SDL_GetRenderOutputSize(r, w, h); }
SDL_Window * SDLCALL SDL_GetRenderWindow(SDL_Renderer *r) { return r ? r->win : NULL; }
bool SDLCALL SDL_SetRenderTarget(SDL_Renderer *r, SDL_Texture *t) { (void)r; (void)t; return true; }
SDL_Texture * SDLCALL SDL_GetRenderTarget(SDL_Renderer *r) { (void)r; return NULL; }
bool SDLCALL SDL_SetTextureBlendMode(SDL_Texture *texture, SDL_BlendMode m)
{ struct HercTex *t = (struct HercTex *)texture; if (!t) return false; t->blend_mode = m; return true; }
bool SDLCALL SDL_GetTextureBlendMode(SDL_Texture *texture, SDL_BlendMode *m)
{ struct HercTex *t = (struct HercTex *)texture; if (m) *m = t ? t->blend_mode : SDL_BLENDMODE_NONE; return true; }
bool SDLCALL SDL_SetTextureColorMod(SDL_Texture *t, Uint8 r, Uint8 g, Uint8 b) { (void)t; (void)r; (void)g; (void)b; return true; }
bool SDLCALL SDL_GetTextureColorMod(SDL_Texture *t, Uint8 *r, Uint8 *g, Uint8 *b) { (void)t; if (r) *r = 255; if (g) *g = 255; if (b) *b = 255; return true; }
bool SDLCALL SDL_SetTextureAlphaMod(SDL_Texture *t, Uint8 a) { (void)t; (void)a; return true; }
bool SDLCALL SDL_GetTextureAlphaMod(SDL_Texture *t, Uint8 *a) { (void)t; if (a) *a = 255; return true; }
bool SDLCALL SDL_SetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode m)
{ struct HercTex *t = (struct HercTex *)texture; if (!t) return false; t->scale_mode = m; return true; }
bool SDLCALL SDL_GetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode *m)
{ struct HercTex *t = (struct HercTex *)texture; if (m) *m = t ? t->scale_mode : SDL_SCALEMODE_LINEAR; return true; }
bool SDLCALL SDL_RenderCoordinatesFromWindow(SDL_Renderer *r, float wx, float wy, float *x, float *y) { (void)r; if (x) *x = wx; if (y) *y = wy; return true; }
bool SDLCALL SDL_RenderCoordinatesToWindow(SDL_Renderer *r, float x, float y, float *wx, float *wy) { (void)r; if (wx) *wx = x; if (wy) *wy = y; return true; }
bool SDLCALL SDL_RenderDebugText(SDL_Renderer *r, float x, float y, const char *s) { (void)r; (void)x; (void)y; (void)s; return true; }
bool SDLCALL SDL_RenderDebugTextFormat(SDL_Renderer *r, float x, float y, const char *fmt, ...) { (void)r; (void)x; (void)y; (void)fmt; return true; }
SDL_BlendMode SDLCALL SDL_ComposeCustomBlendMode(SDL_BlendFactor a, SDL_BlendFactor b, SDL_BlendOperation c, SDL_BlendFactor d, SDL_BlendFactor e, SDL_BlendOperation f)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; return SDL_BLENDMODE_BLEND; }
