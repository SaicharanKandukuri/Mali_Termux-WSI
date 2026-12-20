/*
 * shim_bcn.h - BCn (S3TC / RGTC / BPTC-BC7) on GLES via on-the-fly GPU transcoding to ASTC 4x4.
 * C interface to shim_bcn.cpp (which wraps gl_desktop_astc.h). Include from libGLESv2_shim.c.
 */
#ifndef SHIM_BCN_H
#define SHIM_BCN_H

#ifdef __cplusplus
extern "C" {
#endif

/* getProc must resolve the REAL driver entry points (dlsym on the Mali handle), never the shim's
 * own exports, otherwise the transcoder would recurse into the shim hooks. Returns 0 on success. */
int  bcn_init(void* (*getProc)(const char*));

/* 1 if this BC internal format is handled (BC1-BC5, BC7 incl. sRGB; not BC6H, not signed RGTC). */
int  bcn_supported_ifmt(unsigned bc_ifmt);

/* ASTC 4x4 internal format that replaces a BC internal format (0 if unsupported). */
unsigned bcn_astc_ifmt(unsigned bc_ifmt);

/* Sets texture swizzle on the texture currently bound to `tgt` (BC4 -> R,0,0,1 ; BC5 -> R,A,0,1 ;
 * BC1 RGB -> alpha 1). Call after glTexStorage2D / glCompressedTexImage2D. */
void bcn_apply_swizzle(unsigned tgt, unsigned bc_ifmt);

/* glCompressedTexImage2D / glCompressedTexSubImage2D with a BC format.
 * Return 1 if handled (the caller must not forward), 0 if the caller should forward unchanged. */
int  bcn_compressed_tex_image2d(unsigned tgt, int lvl, unsigned bc_ifmt, int w, int h, int border,
                                int size, const void* data);
int  bcn_compressed_tex_subimage2d(unsigned tgt, int lvl, int x, int y, int w, int h,
                                   unsigned bc_ifmt, int size, const void* data);

/* Extension strings to append to GL_EXTENSIONS. */
int         bcn_ext_count(void);
const char* bcn_ext_name(int i);

/* Formats for GL_COMPRESSED_TEXTURE_FORMATS. Writes up to `max` values, returns the total count. */
int  bcn_formats(unsigned* out, int max);

#ifdef __cplusplus
}
#endif
#endif
