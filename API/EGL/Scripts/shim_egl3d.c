/* Loader glue for EGL_KHR_gl_texture_3D_image .
 * SHIM_EGL_TEX3D unset: handled when an app asks for the 3D target, not advertised.
 *               =1:     also advertised.   =0: disabled. */
#include <pthread.h>
#include <stdlib.h>
#include <EGL/egl.h>

static void *(*drv)(const char *);
#define EGL3D_PROC(n) ((__eglMustCastToProperFunctionPointerType)drv(n))
#include "egl_gl_texture_3d_image.h"

typedef struct node { egl3d_image im; struct node *next; } node;
static node *list;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;

int shim3d_enabled(void)
{
    const char *e = getenv("SHIM_EGL_TEX3D");
    return !e || strcmp(e, "0");
}

int shim3d_advertised(void)
{
    const char *e = getenv("SHIM_EGL_TEX3D");
    return e && !strcmp(e, "1");
}

void *shim3d_create(void *(*resolve)(const char *), void *dpy, void *ctx,
                    void *buf, const int *attr, int *err)
{
    int level = 0, z = 0;
    drv = resolve;
    for (; attr && attr[0] != EGL_NONE; attr += 2) {
        if (attr[0] == EGL_GL_TEXTURE_LEVEL_KHR) level = attr[1];
        else if (attr[0] == EGL_GL_TEXTURE_ZOFFSET_KHR) z = attr[1];
    }
    node *n = calloc(1, sizeof *n);
    if (!n) { *err = EGL_BAD_ALLOC; return NULL; }
    *err = egl3d_create(dpy, ctx, (GLuint)(uintptr_t)buf, level, z, &n->im);
    if (*err != EGL_SUCCESS) { free(n); return NULL; }
    void *img = n->im.image;
    pthread_mutex_lock(&mu);
    n->next = list; list = n;
    pthread_mutex_unlock(&mu);
    return img;
}

/* Returns 1 if the image was ours and has been destroyed. */
int shim3d_destroy(void *dpy, void *img)
{
    node *found = NULL;
    pthread_mutex_lock(&mu);
    for (node **p = &list; *p; p = &(*p)->next)
        if ((*p)->im.image == img && (*p)->im.dpy == dpy) {
            found = *p; *p = found->next;
            break;
        }
    pthread_mutex_unlock(&mu);
    if (!found) return 0;
    egl3d_destroy(&found->im);
    free(found);
    return 1;
}

/* to_3d = 0: texture slice -> image; 1: image -> texture slice.
 * Do not destroy the image from another thread during this call. */
int shim3d_sync(void *dpy, void *img, int to_3d)
{
    egl3d_image copy;
    int found = 0;
    pthread_mutex_lock(&mu);
    for (node *n = list; n; n = n->next)
        if (n->im.image == img && n->im.dpy == dpy) { copy = n->im; found = 1; break; }
    pthread_mutex_unlock(&mu);
    return found ? egl3d_copy(&copy, to_3d) : EGL_BAD_PARAMETER;
}

/* ctx != NULL: context destroyed, forget its textures (names may be reused).
 * ctx == NULL: display terminated, drop all its records. */
void shim3d_drop(void *dpy, void *ctx)
{
    pthread_mutex_lock(&mu);
    for (node **p = &list; *p;) {
        node *n = *p;
        if (n->im.dpy != dpy || (ctx && n->im.ctx != ctx)) { p = &n->next; continue; }
        if (ctx) { n->im.shadow = 0; n->im.ctx = EGL_NO_CONTEXT; p = &n->next; }
        else { *p = n->next; free(n); }
    }
    pthread_mutex_unlock(&mu);
}
