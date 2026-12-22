/* Glue between zf_impl.c and libGLESv2_shim.c. Uses the shim's has_ext_name(). */
extern const char *const zf_extensions[];
void *zf_get_proc(const char *name);

/* The implementations need ES 3.1. */
static int zf_ready(void) {
    int maj = 0, min = 0;
    const char *v = real_glGetString ? (const char *)real_glGetString(0x1F02 /* GL_VERSION */) : NULL;
    if (!v || sscanf(v, "OpenGL ES %d.%d", &maj, &min) != 2) return 0;
    return maj > 3 || (maj == 3 && min >= 1);
}
static int zf_blend_ok(void) {
#ifdef GLES_CM_SHIM
    return 0;
#else
    return zf_ready() && has_ext_name("GL_ARM_shader_framebuffer_fetch") &&
           !has_ext_name("GL_EXT_blend_func_extended");
#endif
}
/* n-th extension we add (the driver does not expose it), or NULL. */
static const char *zf_name(int n) {
    if (!zf_ready()) return NULL;
    for (int i = 0; zf_extensions[i]; i++)
        if (!has_ext_name(zf_extensions[i]) && n-- == 0) return zf_extensions[i];
    if (zf_blend_ok() && n-- == 0) return "GL_EXT_blend_func_extended";
    if (zf_clip_enabled() && !has_ext_name("GL_EXT_clip_control") && n-- == 0) return "GL_EXT_clip_control";
    if (zf_fl_enabled() && !has_ext_name("GL_OES_texture_float_linear") && n-- == 0) return "GL_OES_texture_float_linear";
    return NULL;
}
static int zf_count(void) {
    int n = 0;
    while (zf_name(n)) n++;
    return n;
}
/* This driver (r32p1) exposes none of these natively, so ours are always returned.
 * Mali's eglGetProcAddress is not a reliable support test. */
static void *zf_hook(const char *name) {
    void *p = zf_blend_hook(name);
    return p ? p : zf_get_proc(name);
}
