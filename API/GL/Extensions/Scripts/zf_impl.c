/* Core gl* calls below must resolve to the real driver, not to your wrappers. */
#include <stdlib.h>
#include <string.h>
#include "../Include/zf_rename.h"
#include "../Include/zf_all.h"
#include <GLES2/gl2ext.h> /* GL_BGRA_EXT */

/* ---- aliases ---- */
void *glMapBufferRangeEXT(GLenum t, GLintptr o, GLsizeiptr l, GLbitfield a) { return glMapBufferRange(t, o, l, a); }
void glFlushMappedBufferRangeEXT(GLenum t, GLintptr o, GLsizeiptr l) { glFlushMappedBufferRange(t, o, l); }
void glDrawArraysInstancedEXT(GLenum m, GLint f, GLsizei c, GLsizei n) { glDrawArraysInstanced(m, f, c, n); }
void glDrawElementsInstancedEXT(GLenum m, GLsizei c, GLenum t, const void *i, GLsizei n) { glDrawElementsInstanced(m, c, t, i, n); }
void glVertexAttribDivisorEXT(GLuint i, GLuint d) { glVertexAttribDivisor(i, d); }
void glDrawBuffersEXT(GLsizei n, const GLenum *b) { glDrawBuffers(n, b); }

/* ---- separate shader objects (ES 3.1 core) ---- */
void glActiveShaderProgramEXT(GLuint pipeline, GLuint program) { glActiveShaderProgram(pipeline, program); }
void glBindProgramPipelineEXT(GLuint pipeline) { glBindProgramPipeline(pipeline); }
GLuint glCreateShaderProgramvEXT(GLenum type, GLsizei count, const GLchar **strings) { return glCreateShaderProgramv(type, count, strings); }
void glDeleteProgramPipelinesEXT(GLsizei n, const GLuint *pipelines) { glDeleteProgramPipelines(n, pipelines); }
void glGenProgramPipelinesEXT(GLsizei n, GLuint *pipelines) { glGenProgramPipelines(n, pipelines); }
void glGetProgramPipelineInfoLogEXT(GLuint pipeline, GLsizei bufSize, GLsizei *length, GLchar *infoLog) { glGetProgramPipelineInfoLog(pipeline, bufSize, length, infoLog); }
void glGetProgramPipelineivEXT(GLuint pipeline, GLenum pname, GLint *params) { glGetProgramPipelineiv(pipeline, pname, params); }
GLboolean glIsProgramPipelineEXT(GLuint pipeline) { return glIsProgramPipeline(pipeline); }
void glProgramParameteriEXT(GLuint program, GLenum pname, GLint value) { glProgramParameteri(program, pname, value); }
void glUseProgramStagesEXT(GLuint pipeline, GLbitfield stages, GLuint program) { glUseProgramStages(pipeline, stages, program); }
void glValidateProgramPipelineEXT(GLuint pipeline) { glValidateProgramPipeline(pipeline); }
void glProgramUniform1fEXT(GLuint program, GLint location, GLfloat v0) { glProgramUniform1f(program, location, v0); }
void glProgramUniform1fvEXT(GLuint program, GLint location, GLsizei count, const GLfloat *value) { glProgramUniform1fv(program, location, count, value); }
void glProgramUniform2fEXT(GLuint program, GLint location, GLfloat v0, GLfloat v1) { glProgramUniform2f(program, location, v0, v1); }
void glProgramUniform2fvEXT(GLuint program, GLint location, GLsizei count, const GLfloat *value) { glProgramUniform2fv(program, location, count, value); }
void glProgramUniform3fEXT(GLuint program, GLint location, GLfloat v0, GLfloat v1, GLfloat v2) { glProgramUniform3f(program, location, v0, v1, v2); }
void glProgramUniform3fvEXT(GLuint program, GLint location, GLsizei count, const GLfloat *value) { glProgramUniform3fv(program, location, count, value); }
void glProgramUniform4fEXT(GLuint program, GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) { glProgramUniform4f(program, location, v0, v1, v2, v3); }
void glProgramUniform4fvEXT(GLuint program, GLint location, GLsizei count, const GLfloat *value) { glProgramUniform4fv(program, location, count, value); }
void glProgramUniform1iEXT(GLuint program, GLint location, GLint v0) { glProgramUniform1i(program, location, v0); }
void glProgramUniform1ivEXT(GLuint program, GLint location, GLsizei count, const GLint *value) { glProgramUniform1iv(program, location, count, value); }
void glProgramUniform2iEXT(GLuint program, GLint location, GLint v0, GLint v1) { glProgramUniform2i(program, location, v0, v1); }
void glProgramUniform2ivEXT(GLuint program, GLint location, GLsizei count, const GLint *value) { glProgramUniform2iv(program, location, count, value); }
void glProgramUniform3iEXT(GLuint program, GLint location, GLint v0, GLint v1, GLint v2) { glProgramUniform3i(program, location, v0, v1, v2); }
void glProgramUniform3ivEXT(GLuint program, GLint location, GLsizei count, const GLint *value) { glProgramUniform3iv(program, location, count, value); }
void glProgramUniform4iEXT(GLuint program, GLint location, GLint v0, GLint v1, GLint v2, GLint v3) { glProgramUniform4i(program, location, v0, v1, v2, v3); }
void glProgramUniform4ivEXT(GLuint program, GLint location, GLsizei count, const GLint *value) { glProgramUniform4iv(program, location, count, value); }
void glProgramUniform1uiEXT(GLuint program, GLint location, GLuint v0) { glProgramUniform1ui(program, location, v0); }
void glProgramUniform1uivEXT(GLuint program, GLint location, GLsizei count, const GLuint *value) { glProgramUniform1uiv(program, location, count, value); }
void glProgramUniform2uiEXT(GLuint program, GLint location, GLuint v0, GLuint v1) { glProgramUniform2ui(program, location, v0, v1); }
void glProgramUniform2uivEXT(GLuint program, GLint location, GLsizei count, const GLuint *value) { glProgramUniform2uiv(program, location, count, value); }
void glProgramUniform3uiEXT(GLuint program, GLint location, GLuint v0, GLuint v1, GLuint v2) { glProgramUniform3ui(program, location, v0, v1, v2); }
void glProgramUniform3uivEXT(GLuint program, GLint location, GLsizei count, const GLuint *value) { glProgramUniform3uiv(program, location, count, value); }
void glProgramUniform4uiEXT(GLuint program, GLint location, GLuint v0, GLuint v1, GLuint v2, GLuint v3) { glProgramUniform4ui(program, location, v0, v1, v2, v3); }
void glProgramUniform4uivEXT(GLuint program, GLint location, GLsizei count, const GLuint *value) { glProgramUniform4uiv(program, location, count, value); }
void glProgramUniformMatrix2fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix2fv(program, location, count, transpose, value); }
void glProgramUniformMatrix3fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix3fv(program, location, count, transpose, value); }
void glProgramUniformMatrix4fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix4fv(program, location, count, transpose, value); }
void glProgramUniformMatrix2x3fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix2x3fv(program, location, count, transpose, value); }
void glProgramUniformMatrix3x2fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix3x2fv(program, location, count, transpose, value); }
void glProgramUniformMatrix2x4fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix2x4fv(program, location, count, transpose, value); }
void glProgramUniformMatrix4x2fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix4x2fv(program, location, count, transpose, value); }
void glProgramUniformMatrix3x4fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix3x4fv(program, location, count, transpose, value); }
void glProgramUniformMatrix4x3fvEXT(GLuint program, GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) { glProgramUniformMatrix4x3fv(program, location, count, transpose, value); }

/* ---- multi draw ---- */
void glMultiDrawArraysEXT(GLenum mode, const GLint *first, const GLsizei *count, GLsizei n) {
    for (GLsizei i = 0; i < n; i++) if (count[i]) glDrawArrays(mode, first[i], count[i]);
}
void glMultiDrawElementsEXT(GLenum mode, const GLsizei *count, GLenum type, const void *const *idx, GLsizei n) {
    for (GLsizei i = 0; i < n; i++) if (count[i]) glDrawElements(mode, count[i], type, idx[i]);
}
void glMultiDrawArraysIndirectEXT(GLenum mode, const void *ind, GLsizei n, GLsizei stride) {
    const char *p = ind;
    if (!stride) stride = 16;
    for (GLsizei i = 0; i < n; i++) glDrawArraysIndirect(mode, p + (size_t)i * stride);
}
void glMultiDrawElementsIndirectEXT(GLenum mode, GLenum type, const void *ind, GLsizei n, GLsizei stride) {
    const char *p = ind;
    if (!stride) stride = 20;
    for (GLsizei i = 0; i < n; i++) glDrawElementsIndirect(mode, type, p + (size_t)i * stride);
}

/* ---- base instance ----
 * Instanced element = instance / divisor + baseinstance, so shift by baseinstance * stride.
 * gl_InstanceID is unaffected, as the spec requires. */
#define MAXA 32
static int type_size(GLenum t) {
    switch (t) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: case GL_HALF_FLOAT: return 2;
    default: return 4;
    }
}
/* dir = +1 applies the shift, -1 restores it. */
static void shift_instances(GLuint base, int dir) {
    GLint vao = 0, na = 0, abuf = 0;
    unsigned done = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS, &na);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &abuf);
    for (GLint i = 0; i < na && i < MAXA; i++) {
        GLint on = 0;
        glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &on);
        if (!on) continue;
        if (vao) { /* separate binding model */
            GLint b = 0, div = 0, stride = 0, buf = 0;
            GLint64 off = 0;
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_BINDING, &b);
            if (b >= MAXA || (done & (1u << b))) continue;
            done |= 1u << b;
            glGetIntegeri_v(GL_VERTEX_BINDING_DIVISOR, b, &div);
            if (!div) continue;
            glGetIntegeri_v(GL_VERTEX_BINDING_STRIDE, b, &stride);
            glGetIntegeri_v(GL_VERTEX_BINDING_BUFFER, b, &buf);
            glGetInteger64i_v(GL_VERTEX_BINDING_OFFSET, b, &off);
            glBindVertexBuffer(b, buf, (GLintptr)(off + (GLint64)dir * base * stride), stride);
        } else { /* default VAO: glBindVertexBuffer is not allowed */
            GLint div = 0, size = 4, type = 0, norm = 0, integer = 0, stride = 0, buf = 0;
            void *ptr = NULL;
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &div);
            if (!div) continue;
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_SIZE, &size);
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &norm);
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_INTEGER, &integer);
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
            glGetVertexAttribiv(i, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buf);
            glGetVertexAttribPointerv(i, GL_VERTEX_ATTRIB_ARRAY_POINTER, &ptr);
            int packed = type == GL_INT_2_10_10_10_REV || type == GL_UNSIGNED_INT_2_10_10_10_REV;
            ptrdiff_t step = stride ? stride : (packed ? 4 : size * type_size(type));
            const void *np = (const char *)ptr + dir * (ptrdiff_t)base * step;
            glBindBuffer(GL_ARRAY_BUFFER, buf);
            if (integer) glVertexAttribIPointer(i, size, type, stride, np);
            else glVertexAttribPointer(i, size, type, norm, stride, np);
        }
    }
    glBindBuffer(GL_ARRAY_BUFFER, abuf);
}
void glDrawArraysInstancedBaseInstanceEXT(GLenum m, GLint f, GLsizei c, GLsizei n, GLuint base) {
    shift_instances(base, 1); glDrawArraysInstanced(m, f, c, n); shift_instances(base, -1);
}
void glDrawElementsInstancedBaseInstanceEXT(GLenum m, GLsizei c, GLenum t, const void *i, GLsizei n, GLuint base) {
    shift_instances(base, 1); glDrawElementsInstanced(m, c, t, i, n); shift_instances(base, -1);
}
void glDrawElementsInstancedBaseVertexBaseInstanceEXT(GLenum m, GLsizei c, GLenum t, const void *i, GLsizei n, GLint bv, GLuint base) {
    shift_instances(base, 1); glDrawElementsInstancedBaseVertex(m, c, t, i, n, bv); shift_instances(base, -1);
}

/* ---- clear texture ---- */
static size_t texel_size(GLenum format, GLenum type) {
    size_t n;
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1: return 2;
    case GL_UNSIGNED_INT_2_10_10_10_REV: case GL_UNSIGNED_INT_10F_11F_11F_REV:
    case GL_UNSIGNED_INT_5_9_9_9_REV: case GL_UNSIGNED_INT_24_8: return 4;
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV: return 8;
    }
    switch (format) {
    case GL_RG: case GL_RG_INTEGER: case GL_LUMINANCE_ALPHA: n = 2; break;
    case GL_RGB: case GL_RGB_INTEGER: n = 3; break;
    case GL_RGBA: case GL_RGBA_INTEGER: case GL_BGRA_EXT: n = 4; break;
    default: n = 1;
    }
    return n * type_size(type);
}
/* GLES cannot query a texture's target, so probe. This consumes pending GL errors. */
static GLenum find_target(GLuint tex) {
    static const GLenum t[] = {GL_TEXTURE_2D, GL_TEXTURE_2D_ARRAY, GL_TEXTURE_3D, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_ARRAY};
    static const GLenum q[] = {GL_TEXTURE_BINDING_2D, GL_TEXTURE_BINDING_2D_ARRAY, GL_TEXTURE_BINDING_3D, GL_TEXTURE_BINDING_CUBE_MAP, GL_TEXTURE_BINDING_CUBE_MAP_ARRAY};
    while (glGetError() != GL_NO_ERROR) {}
    for (int i = 0; i < 5; i++) {
        GLint old = 0;
        glGetIntegerv(q[i], &old);
        glBindTexture(t[i], tex);
        if (glGetError() == GL_NO_ERROR) { glBindTexture(t[i], old); return t[i]; }
    }
    return 0;
}
static void clear_tex(GLuint tex, GLint level, int full, GLint x, GLint y, GLint z,
                      GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, const void *data) {
    static const GLenum up[] = {GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_IMAGE_HEIGHT,
                                GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SKIP_ROWS, GL_UNPACK_SKIP_IMAGES};
    GLenum target = find_target(tex);
    if (!target) return;
    GLenum bq = target == GL_TEXTURE_2D ? GL_TEXTURE_BINDING_2D : target == GL_TEXTURE_2D_ARRAY ? GL_TEXTURE_BINDING_2D_ARRAY :
                target == GL_TEXTURE_3D ? GL_TEXTURE_BINDING_3D : target == GL_TEXTURE_CUBE_MAP ? GL_TEXTURE_BINDING_CUBE_MAP :
                GL_TEXTURE_BINDING_CUBE_MAP_ARRAY;
    GLint old = 0, pbo = 0, saved[6];
    glGetIntegerv(bq, &old);
    glBindTexture(target, tex);
    int cube = target == GL_TEXTURE_CUBE_MAP;
    if (full) {
        GLenum face = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X : target;
        glGetTexLevelParameteriv(face, level, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(face, level, GL_TEXTURE_HEIGHT, &h);
        glGetTexLevelParameteriv(face, level, GL_TEXTURE_DEPTH, &d);
        if (cube) d = 6;
    }
    size_t ts = texel_size(format, type), texels = (size_t)w * h;
    unsigned char *buf = calloc(texels ? texels : 1, ts);
    if (buf) {
        if (data) for (size_t i = 0; i < texels; i++) memcpy(buf + i * ts, data, ts);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &pbo);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        for (int i = 0; i < 6; i++) { glGetIntegerv(up[i], &saved[i]); glPixelStorei(up[i], i ? 0 : 1); }
        for (GLint k = z; k < z + d; k++) { /* one slice at a time keeps the buffer small */
            if (target == GL_TEXTURE_2D) glTexSubImage2D(target, level, x, y, w, h, format, type, buf);
            else if (cube) glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + k, level, x, y, w, h, format, type, buf);
            else glTexSubImage3D(target, level, x, y, k, w, h, 1, format, type, buf);
        }
        for (int i = 0; i < 6; i++) glPixelStorei(up[i], saved[i]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
        free(buf);
    }
    glBindTexture(target, old);
}
void glClearTexImageEXT(GLuint t, GLint l, GLenum f, GLenum ty, const void *data) {
    clear_tex(t, l, 1, 0, 0, 0, 0, 0, 1, f, ty, data);
}
void glClearTexSubImageEXT(GLuint t, GLint l, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum f, GLenum ty, const void *data) {
    clear_tex(t, l, 0, x, y, z, w, h, d, f, ty, data);
}

/* ---- debug marker / label ---- */
void glPushGroupMarkerEXT(GLsizei len, const GLchar *m) {
    glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, 0, len ? len : -1, m ? m : "");
}
void glPopGroupMarkerEXT(void) { glPopDebugGroup(); }
void glInsertEventMarkerEXT(GLsizei len, const GLchar *m) {
    glDebugMessageInsert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 0, GL_DEBUG_SEVERITY_NOTIFICATION, len ? len : -1, m ? m : "");
}
static GLenum khr_type(GLenum t) {
    switch (t) {
    case GL_BUFFER_OBJECT_EXT: return GL_BUFFER;
    case GL_SHADER_OBJECT_EXT: return GL_SHADER;
    case GL_PROGRAM_OBJECT_EXT: return GL_PROGRAM;
    case GL_QUERY_OBJECT_EXT: return GL_QUERY;
    case GL_VERTEX_ARRAY_OBJECT_EXT: return GL_VERTEX_ARRAY;
    case GL_PROGRAM_PIPELINE_OBJECT_EXT: return GL_PROGRAM_PIPELINE;
    default: return t;
    }
}
void glLabelObjectEXT(GLenum t, GLuint o, GLsizei len, const GLchar *label) {
    glObjectLabel(khr_type(t), o, len ? len : -1, label);
}
void glGetObjectLabelEXT(GLenum t, GLuint o, GLsizei size, GLsizei *len, GLchar *label) {
    glGetObjectLabel(khr_type(t), o, size, len, label);
}

/* ---- hook into glGetString(i) and eglGetProcAddress ---- */
const char *const zf_extensions[] = {
    "GL_EXT_map_buffer_range",
    "GL_EXT_instanced_arrays",
    "GL_EXT_draw_buffers",
    "GL_EXT_separate_shader_objects",
    "GL_EXT_multi_draw_arrays",
    "GL_EXT_multi_draw_indirect",
    "GL_EXT_clear_texture",
    "GL_EXT_debug_marker",
    "GL_EXT_debug_label",
    "GL_EXT_base_instance",
    0
};
void *zf_get_proc(const char *name) {
    if (!strcmp(name, "glMapBufferRangeEXT")) return (void *)glMapBufferRangeEXT;
    if (!strcmp(name, "glFlushMappedBufferRangeEXT")) return (void *)glFlushMappedBufferRangeEXT;
    if (!strcmp(name, "glDrawArraysInstancedEXT")) return (void *)glDrawArraysInstancedEXT;
    if (!strcmp(name, "glDrawElementsInstancedEXT")) return (void *)glDrawElementsInstancedEXT;
    if (!strcmp(name, "glVertexAttribDivisorEXT")) return (void *)glVertexAttribDivisorEXT;
    if (!strcmp(name, "glDrawBuffersEXT")) return (void *)glDrawBuffersEXT;
    if (!strcmp(name, "glActiveShaderProgramEXT")) return (void *)glActiveShaderProgramEXT;
    if (!strcmp(name, "glBindProgramPipelineEXT")) return (void *)glBindProgramPipelineEXT;
    if (!strcmp(name, "glCreateShaderProgramvEXT")) return (void *)glCreateShaderProgramvEXT;
    if (!strcmp(name, "glDeleteProgramPipelinesEXT")) return (void *)glDeleteProgramPipelinesEXT;
    if (!strcmp(name, "glGenProgramPipelinesEXT")) return (void *)glGenProgramPipelinesEXT;
    if (!strcmp(name, "glGetProgramPipelineInfoLogEXT")) return (void *)glGetProgramPipelineInfoLogEXT;
    if (!strcmp(name, "glGetProgramPipelineivEXT")) return (void *)glGetProgramPipelineivEXT;
    if (!strcmp(name, "glIsProgramPipelineEXT")) return (void *)glIsProgramPipelineEXT;
    if (!strcmp(name, "glProgramParameteriEXT")) return (void *)glProgramParameteriEXT;
    if (!strcmp(name, "glUseProgramStagesEXT")) return (void *)glUseProgramStagesEXT;
    if (!strcmp(name, "glValidateProgramPipelineEXT")) return (void *)glValidateProgramPipelineEXT;
    if (!strcmp(name, "glProgramUniform1fEXT")) return (void *)glProgramUniform1fEXT;
    if (!strcmp(name, "glProgramUniform1fvEXT")) return (void *)glProgramUniform1fvEXT;
    if (!strcmp(name, "glProgramUniform2fEXT")) return (void *)glProgramUniform2fEXT;
    if (!strcmp(name, "glProgramUniform2fvEXT")) return (void *)glProgramUniform2fvEXT;
    if (!strcmp(name, "glProgramUniform3fEXT")) return (void *)glProgramUniform3fEXT;
    if (!strcmp(name, "glProgramUniform3fvEXT")) return (void *)glProgramUniform3fvEXT;
    if (!strcmp(name, "glProgramUniform4fEXT")) return (void *)glProgramUniform4fEXT;
    if (!strcmp(name, "glProgramUniform4fvEXT")) return (void *)glProgramUniform4fvEXT;
    if (!strcmp(name, "glProgramUniform1iEXT")) return (void *)glProgramUniform1iEXT;
    if (!strcmp(name, "glProgramUniform1ivEXT")) return (void *)glProgramUniform1ivEXT;
    if (!strcmp(name, "glProgramUniform2iEXT")) return (void *)glProgramUniform2iEXT;
    if (!strcmp(name, "glProgramUniform2ivEXT")) return (void *)glProgramUniform2ivEXT;
    if (!strcmp(name, "glProgramUniform3iEXT")) return (void *)glProgramUniform3iEXT;
    if (!strcmp(name, "glProgramUniform3ivEXT")) return (void *)glProgramUniform3ivEXT;
    if (!strcmp(name, "glProgramUniform4iEXT")) return (void *)glProgramUniform4iEXT;
    if (!strcmp(name, "glProgramUniform4ivEXT")) return (void *)glProgramUniform4ivEXT;
    if (!strcmp(name, "glProgramUniform1uiEXT")) return (void *)glProgramUniform1uiEXT;
    if (!strcmp(name, "glProgramUniform1uivEXT")) return (void *)glProgramUniform1uivEXT;
    if (!strcmp(name, "glProgramUniform2uiEXT")) return (void *)glProgramUniform2uiEXT;
    if (!strcmp(name, "glProgramUniform2uivEXT")) return (void *)glProgramUniform2uivEXT;
    if (!strcmp(name, "glProgramUniform3uiEXT")) return (void *)glProgramUniform3uiEXT;
    if (!strcmp(name, "glProgramUniform3uivEXT")) return (void *)glProgramUniform3uivEXT;
    if (!strcmp(name, "glProgramUniform4uiEXT")) return (void *)glProgramUniform4uiEXT;
    if (!strcmp(name, "glProgramUniform4uivEXT")) return (void *)glProgramUniform4uivEXT;
    if (!strcmp(name, "glProgramUniformMatrix2fvEXT")) return (void *)glProgramUniformMatrix2fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix3fvEXT")) return (void *)glProgramUniformMatrix3fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix4fvEXT")) return (void *)glProgramUniformMatrix4fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix2x3fvEXT")) return (void *)glProgramUniformMatrix2x3fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix3x2fvEXT")) return (void *)glProgramUniformMatrix3x2fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix2x4fvEXT")) return (void *)glProgramUniformMatrix2x4fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix4x2fvEXT")) return (void *)glProgramUniformMatrix4x2fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix3x4fvEXT")) return (void *)glProgramUniformMatrix3x4fvEXT;
    if (!strcmp(name, "glProgramUniformMatrix4x3fvEXT")) return (void *)glProgramUniformMatrix4x3fvEXT;
    if (!strcmp(name, "glMultiDrawArraysEXT")) return (void *)glMultiDrawArraysEXT;
    if (!strcmp(name, "glMultiDrawElementsEXT")) return (void *)glMultiDrawElementsEXT;
    if (!strcmp(name, "glMultiDrawArraysIndirectEXT")) return (void *)glMultiDrawArraysIndirectEXT;
    if (!strcmp(name, "glMultiDrawElementsIndirectEXT")) return (void *)glMultiDrawElementsIndirectEXT;
    if (!strcmp(name, "glClearTexImageEXT")) return (void *)glClearTexImageEXT;
    if (!strcmp(name, "glClearTexSubImageEXT")) return (void *)glClearTexSubImageEXT;
    if (!strcmp(name, "glInsertEventMarkerEXT")) return (void *)glInsertEventMarkerEXT;
    if (!strcmp(name, "glPushGroupMarkerEXT")) return (void *)glPushGroupMarkerEXT;
    if (!strcmp(name, "glPopGroupMarkerEXT")) return (void *)glPopGroupMarkerEXT;
    if (!strcmp(name, "glLabelObjectEXT")) return (void *)glLabelObjectEXT;
    if (!strcmp(name, "glGetObjectLabelEXT")) return (void *)glGetObjectLabelEXT;
    if (!strcmp(name, "glDrawArraysInstancedBaseInstanceEXT")) return (void *)glDrawArraysInstancedBaseInstanceEXT;
    if (!strcmp(name, "glDrawElementsInstancedBaseInstanceEXT")) return (void *)glDrawElementsInstancedBaseInstanceEXT;
    if (!strcmp(name, "glDrawElementsInstancedBaseVertexBaseInstanceEXT")) return (void *)glDrawElementsInstancedBaseVertexBaseInstanceEXT;
    return 0;
}
