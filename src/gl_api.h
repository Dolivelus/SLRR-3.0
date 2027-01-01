// The GL entry points, on a desktop driver.
//
// OpenGL ES hands you every function by just linking libGLESv2. Desktop GL
// does not: the system library exports GL 1.1 and nothing else, and the
// forty-odd functions a modern renderer needs have to be fetched one at a
// time at run time. That is the whole of this file.
//
// It exists so that Windows can reach the GPU with no dependencies at all -
// no ANGLE, no DLLs to ship, straight to the vendor's driver. The enums are
// written out rather than taken from glext.h, because MSVC does not ship one
// and a renderer should not need a package manager to find a constant.
//
// On GLES (Android, and Linux through EGL) none of this compiles: the real
// headers are used and the calls link directly, as before.
#pragma once

#if !defined(SLRR_GL_DESKTOP)

#include <GLES3/gl3.h>

#else   // ---------------------------------------------------- desktop GL

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <GL/gl.h>
#include <cstddef>

// Types GL 1.1 never needed.
typedef char          GLchar;
typedef ptrdiff_t     GLsizeiptr;
typedef ptrdiff_t     GLintptr;

// Enums beyond 1.1, by value. Every one of these is used by glrender.cpp.
#define GL_ARRAY_BUFFER                   0x8892
#define GL_MAP_WRITE_BIT                  0x0002
#define GL_MAP_INVALIDATE_RANGE_BIT       0x0004
#define GL_MAP_UNSYNCHRONIZED_BIT         0x0020
#define GL_ELEMENT_ARRAY_BUFFER           0x8893
#define GL_STATIC_DRAW                    0x88E4
#define GL_STREAM_DRAW                    0x88E0
#define GL_FRAGMENT_SHADER                0x8B30
#define GL_VERTEX_SHADER                  0x8B31
#define GL_COMPILE_STATUS                 0x8B81
#define GL_LINK_STATUS                    0x8B82
#define GL_FRAMEBUFFER                    0x8D40
#define GL_RENDERBUFFER                   0x8D41
#define GL_COLOR_ATTACHMENT0              0x8CE0
#define GL_DEPTH_ATTACHMENT               0x8D00
#define GL_FRAMEBUFFER_COMPLETE           0x8CD5
#define GL_DEPTH_COMPONENT24              0x81A6
#define GL_RGBA8                          0x8058
#define GL_TEXTURE0                       0x84C0
#define GL_TEXTURE1                       0x84C1
#define GL_TEXTURE2                       0x84C2
#define GL_TEXTURE3                       0x84C3
#define GL_TEXTURE_MAX_LEVEL              0x813D
#define GL_LINEAR_MIPMAP_NEAREST          0x2701
#define GL_NUM_EXTENSIONS                 0x821D
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS 0x86A2
#define GL_CLAMP_TO_EDGE                  0x812F
// used by the Direct3D 9 layer (d3d9gl.cpp)
#define GL_FUNC_ADD                       0x8006
#define GL_MIN                            0x8007
#define GL_MAX                            0x8008
#define GL_FUNC_SUBTRACT                  0x800A
#define GL_FUNC_REVERSE_SUBTRACT          0x800B
#define GL_CONSTANT_COLOR                 0x8001
#define GL_ONE_MINUS_CONSTANT_COLOR       0x8002
#define GL_TEXTURE_CUBE_MAP               0x8513
#define GL_TEXTURE_CUBE_MAP_POSITIVE_X    0x8515
#define GL_MIRRORED_REPEAT                0x8370
#define GL_TEXTURE_WRAP_R                 0x8072
#define GL_TEXTURE_MIN_LOD                0x813A
#define GL_TEXTURE_BASE_LEVEL             0x813C
#define GL_DEPTH24_STENCIL8               0x88F0
#define GL_DEPTH_STENCIL_ATTACHMENT       0x821A
#define GL_INCR_WRAP                      0x8507
#define GL_DECR_WRAP                      0x8508
#define GL_DYNAMIC_DRAW                   0x88E8
#define GL_NEAREST_MIPMAP_LINEAR          0x2702
#define GL_LINEAR_MIPMAP_LINEAR           0x2703
#define GL_NEAREST_MIPMAP_NEAREST         0x2700
#define GL_SAMPLES_PASSED                 0x8914
#define GL_HALF_FLOAT                     0x140B
#define GL_READ_FRAMEBUFFER               0x8CA8
#define GL_DRAW_FRAMEBUFFER               0x8CA9
#define GL_ANY_SAMPLES_PASSED             0x8C2F
#define GL_QUERY_RESULT                   0x8866
#define GL_QUERY_RESULT_AVAILABLE         0x8867
// glDepthRangef is GL 4.1; 1.0 has the double one
#define glDepthRangef(n, f)               glDepthRange((double)(n), (double)(f))

// Desktop GL spells this one with a double and no 'f'.
#define glClearDepthf(v)                  glClearDepth((double)(v))

#ifdef __cplusplus
extern "C" {
#endif

typedef void (APIENTRY *PFN_GLACTIVETEXTURE)(GLenum texture);
typedef void (APIENTRY *PFN_GLATTACHSHADER)(GLuint program, GLuint shader);
typedef void (APIENTRY *PFN_GLBINDBUFFER)(GLenum target, GLuint buffer);
typedef void (APIENTRY *PFN_GLBINDFRAMEBUFFER)(GLenum target, GLuint framebuffer);
typedef void (APIENTRY *PFN_GLBINDRENDERBUFFER)(GLenum target, GLuint renderbuffer);
typedef void (APIENTRY *PFN_GLBINDVERTEXARRAY)(GLuint array);
typedef void (APIENTRY *PFN_GLBUFFERDATA)(GLenum target, GLsizeiptr size, const void* data, GLenum usage);
typedef void (APIENTRY *PFN_GLBUFFERSUBDATA)(GLenum target, GLintptr offset, GLsizeiptr size, const void* data);
typedef void* (APIENTRY *PFN_GLMAPBUFFERRANGE)(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access);
typedef GLboolean (APIENTRY *PFN_GLUNMAPBUFFER)(GLenum target);
typedef GLenum (APIENTRY *PFN_GLCHECKFRAMEBUFFERSTATUS)(GLenum target);
typedef void (APIENTRY *PFN_GLCOMPILESHADER)(GLuint shader);
typedef void (APIENTRY *PFN_GLCOMPRESSEDTEXIMAGE2D)(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const void* data);
typedef GLuint (APIENTRY *PFN_GLCREATEPROGRAM)(void);
typedef GLuint (APIENTRY *PFN_GLCREATESHADER)(GLenum type);
typedef void (APIENTRY *PFN_GLDELETEBUFFERS)(GLsizei n, const GLuint* buffers);
typedef void (APIENTRY *PFN_GLDELETEFRAMEBUFFERS)(GLsizei n, const GLuint* framebuffers);
typedef void (APIENTRY *PFN_GLDELETEPROGRAM)(GLuint program);
typedef void (APIENTRY *PFN_GLDELETERENDERBUFFERS)(GLsizei n, const GLuint* renderbuffers);
typedef void (APIENTRY *PFN_GLDELETESHADER)(GLuint shader);
typedef void (APIENTRY *PFN_GLDELETEVERTEXARRAYS)(GLsizei n, const GLuint* arrays);
typedef void (APIENTRY *PFN_GLDISABLEVERTEXATTRIBARRAY)(GLuint index);
typedef void (APIENTRY *PFN_GLENABLEVERTEXATTRIBARRAY)(GLuint index);
typedef void (APIENTRY *PFN_GLFRAMEBUFFERRENDERBUFFER)(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer);
typedef void (APIENTRY *PFN_GLFRAMEBUFFERTEXTURE2D)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
typedef void (APIENTRY *PFN_GLGENBUFFERS)(GLsizei n, GLuint* buffers);
typedef void (APIENTRY *PFN_GLGENFRAMEBUFFERS)(GLsizei n, GLuint* framebuffers);
typedef void (APIENTRY *PFN_GLGENERATEMIPMAP)(GLenum target);
typedef void (APIENTRY *PFN_GLGENRENDERBUFFERS)(GLsizei n, GLuint* renderbuffers);
typedef void (APIENTRY *PFN_GLGENVERTEXARRAYS)(GLsizei n, GLuint* arrays);
typedef void (APIENTRY *PFN_GLGETPROGRAMINFOLOG)(GLuint program, GLsizei bufSize, GLsizei* length, GLchar* infoLog);
typedef void (APIENTRY *PFN_GLGETPROGRAMIV)(GLuint program, GLenum pname, GLint* params);
typedef void (APIENTRY *PFN_GLGETSHADERINFOLOG)(GLuint shader, GLsizei bufSize, GLsizei* length, GLchar* infoLog);
typedef void (APIENTRY *PFN_GLGETSHADERIV)(GLuint shader, GLenum pname, GLint* params);
typedef const GLubyte* (APIENTRY *PFN_GLGETSTRINGI)(GLenum name, GLuint index);
typedef GLint (APIENTRY *PFN_GLGETUNIFORMLOCATION)(GLuint program, const GLchar* name);
typedef void (APIENTRY *PFN_GLLINKPROGRAM)(GLuint program);
typedef void (APIENTRY *PFN_GLRENDERBUFFERSTORAGE)(GLenum target, GLenum internalformat, GLsizei width, GLsizei height);
typedef void (APIENTRY *PFN_GLSHADERSOURCE)(GLuint shader, GLsizei count, const GLchar* const* string, const GLint* length);
typedef void (APIENTRY *PFN_GLUNIFORM1F)(GLint location, GLfloat v0);
typedef void (APIENTRY *PFN_GLUNIFORM1FV)(GLint location, GLsizei count, const GLfloat* value);
typedef void (APIENTRY *PFN_GLUNIFORM1I)(GLint location, GLint v0);
typedef void (APIENTRY *PFN_GLUNIFORM3FV)(GLint location, GLsizei count, const GLfloat* value);
typedef void (APIENTRY *PFN_GLUNIFORMMATRIX4FV)(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value);
typedef void (APIENTRY *PFN_GLUSEPROGRAM)(GLuint program);
typedef void (APIENTRY *PFN_GLBLENDFUNCSEPARATE)(GLenum sfactorRGB, GLenum dfactorRGB, GLenum sfactorAlpha, GLenum dfactorAlpha);
typedef void (APIENTRY *PFN_GLBLENDEQUATIONSEPARATE)(GLenum modeRGB, GLenum modeAlpha);
typedef void (APIENTRY *PFN_GLBLENDCOLOR)(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha);
typedef void (APIENTRY *PFN_GLSTENCILFUNCSEPARATE)(GLenum face, GLenum func, GLint ref, GLuint mask);
typedef void (APIENTRY *PFN_GLSTENCILOPSEPARATE)(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass);
typedef void (APIENTRY *PFN_GLGENSAMPLERS)(GLsizei count, GLuint* samplers);
typedef void (APIENTRY *PFN_GLBINDSAMPLER)(GLuint unit, GLuint sampler);
typedef void (APIENTRY *PFN_GLSAMPLERPARAMETERI)(GLuint sampler, GLenum pname, GLint param);
typedef void (APIENTRY *PFN_GLSAMPLERPARAMETERF)(GLuint sampler, GLenum pname, GLfloat param);
typedef void (APIENTRY *PFN_GLSAMPLERPARAMETERFV)(GLuint sampler, GLenum pname, const GLfloat* param);
typedef void (APIENTRY *PFN_GLUNIFORM4F)(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3);
typedef void (APIENTRY *PFN_GLUNIFORM4FV)(GLint location, GLsizei count, const GLfloat* value);
typedef void (APIENTRY *PFN_GLUNIFORMMATRIX3FV)(GLint location, GLsizei count, GLboolean transpose, const GLfloat* value);
typedef void (APIENTRY *PFN_GLGENQUERIES)(GLsizei n, GLuint* ids);
typedef void (APIENTRY *PFN_GLBEGINQUERY)(GLenum target, GLuint id);
typedef void (APIENTRY *PFN_GLENDQUERY)(GLenum target);
typedef void (APIENTRY *PFN_GLGETQUERYOBJECTUIV)(GLuint id, GLenum pname, GLuint* params);
typedef void (APIENTRY *PFN_GLBLITFRAMEBUFFER)(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter);
typedef void (APIENTRY *PFN_GLDRAWELEMENTSINSTANCED)(GLenum mode, GLsizei count, GLenum type, const void* indices, GLsizei instancecount);
typedef void (APIENTRY *PFN_GLVERTEXATTRIBDIVISOR)(GLuint index, GLuint divisor);
typedef void (APIENTRY *PFN_GLVERTEXATTRIBPOINTER)(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer);

extern PFN_GLACTIVETEXTURE slrr_glActiveTexture;
extern PFN_GLATTACHSHADER slrr_glAttachShader;
extern PFN_GLBINDBUFFER slrr_glBindBuffer;
extern PFN_GLBINDFRAMEBUFFER slrr_glBindFramebuffer;
extern PFN_GLBINDRENDERBUFFER slrr_glBindRenderbuffer;
extern PFN_GLBINDVERTEXARRAY slrr_glBindVertexArray;
extern PFN_GLBUFFERDATA slrr_glBufferData;
extern PFN_GLBUFFERSUBDATA slrr_glBufferSubData;
extern PFN_GLMAPBUFFERRANGE slrr_glMapBufferRange;
extern PFN_GLUNMAPBUFFER slrr_glUnmapBuffer;
extern PFN_GLCHECKFRAMEBUFFERSTATUS slrr_glCheckFramebufferStatus;
extern PFN_GLCOMPILESHADER slrr_glCompileShader;
extern PFN_GLCOMPRESSEDTEXIMAGE2D slrr_glCompressedTexImage2D;
extern PFN_GLCREATEPROGRAM slrr_glCreateProgram;
extern PFN_GLCREATESHADER slrr_glCreateShader;
extern PFN_GLDELETEBUFFERS slrr_glDeleteBuffers;
extern PFN_GLDELETEFRAMEBUFFERS slrr_glDeleteFramebuffers;
extern PFN_GLDELETEPROGRAM slrr_glDeleteProgram;
extern PFN_GLDELETERENDERBUFFERS slrr_glDeleteRenderbuffers;
extern PFN_GLDELETESHADER slrr_glDeleteShader;
extern PFN_GLDELETEVERTEXARRAYS slrr_glDeleteVertexArrays;
extern PFN_GLDISABLEVERTEXATTRIBARRAY slrr_glDisableVertexAttribArray;
extern PFN_GLENABLEVERTEXATTRIBARRAY slrr_glEnableVertexAttribArray;
extern PFN_GLFRAMEBUFFERRENDERBUFFER slrr_glFramebufferRenderbuffer;
extern PFN_GLFRAMEBUFFERTEXTURE2D slrr_glFramebufferTexture2D;
extern PFN_GLGENBUFFERS slrr_glGenBuffers;
extern PFN_GLGENFRAMEBUFFERS slrr_glGenFramebuffers;
extern PFN_GLGENERATEMIPMAP slrr_glGenerateMipmap;
extern PFN_GLGENRENDERBUFFERS slrr_glGenRenderbuffers;
extern PFN_GLGENVERTEXARRAYS slrr_glGenVertexArrays;
extern PFN_GLGETPROGRAMINFOLOG slrr_glGetProgramInfoLog;
extern PFN_GLGETPROGRAMIV slrr_glGetProgramiv;
extern PFN_GLGETSHADERINFOLOG slrr_glGetShaderInfoLog;
extern PFN_GLGETSHADERIV slrr_glGetShaderiv;
extern PFN_GLGETSTRINGI slrr_glGetStringi;
extern PFN_GLGETUNIFORMLOCATION slrr_glGetUniformLocation;
extern PFN_GLLINKPROGRAM slrr_glLinkProgram;
extern PFN_GLRENDERBUFFERSTORAGE slrr_glRenderbufferStorage;
extern PFN_GLSHADERSOURCE slrr_glShaderSource;
extern PFN_GLUNIFORM1F slrr_glUniform1f;
extern PFN_GLUNIFORM1FV slrr_glUniform1fv;
extern PFN_GLUNIFORM1I slrr_glUniform1i;
extern PFN_GLUNIFORM3FV slrr_glUniform3fv;
extern PFN_GLUNIFORMMATRIX4FV slrr_glUniformMatrix4fv;
extern PFN_GLUSEPROGRAM slrr_glUseProgram;
extern PFN_GLVERTEXATTRIBPOINTER slrr_glVertexAttribPointer;
extern PFN_GLBLITFRAMEBUFFER slrr_glBlitFramebuffer;
extern PFN_GLDRAWELEMENTSINSTANCED slrr_glDrawElementsInstanced;
extern PFN_GLVERTEXATTRIBDIVISOR slrr_glVertexAttribDivisor;
extern PFN_GLGENQUERIES slrr_glGenQueries;
extern PFN_GLBEGINQUERY slrr_glBeginQuery;
extern PFN_GLENDQUERY slrr_glEndQuery;
extern PFN_GLGETQUERYOBJECTUIV slrr_glGetQueryObjectuiv;
extern PFN_GLBLENDFUNCSEPARATE slrr_glBlendFuncSeparate;
extern PFN_GLBLENDEQUATIONSEPARATE slrr_glBlendEquationSeparate;
extern PFN_GLBLENDCOLOR slrr_glBlendColor;
extern PFN_GLSTENCILFUNCSEPARATE slrr_glStencilFuncSeparate;
extern PFN_GLSTENCILOPSEPARATE slrr_glStencilOpSeparate;
extern PFN_GLGENSAMPLERS slrr_glGenSamplers;
extern PFN_GLBINDSAMPLER slrr_glBindSampler;
extern PFN_GLSAMPLERPARAMETERI slrr_glSamplerParameteri;
extern PFN_GLSAMPLERPARAMETERF slrr_glSamplerParameterf;
extern PFN_GLSAMPLERPARAMETERFV slrr_glSamplerParameterfv;
extern PFN_GLUNIFORM4F slrr_glUniform4f;
extern PFN_GLUNIFORM4FV slrr_glUniform4fv;
extern PFN_GLUNIFORMMATRIX3FV slrr_glUniformMatrix3fv;

// Fetch them all. False if the driver is missing something we need.
bool slrrGlLoad();

#ifdef __cplusplus
}
#endif

#define glActiveTexture slrr_glActiveTexture
#define glAttachShader slrr_glAttachShader
#define glBindBuffer slrr_glBindBuffer
#define glBindFramebuffer slrr_glBindFramebuffer
#define glBindRenderbuffer slrr_glBindRenderbuffer
#define glBindVertexArray slrr_glBindVertexArray
#define glBufferData slrr_glBufferData
#define glBufferSubData slrr_glBufferSubData
#define glMapBufferRange slrr_glMapBufferRange
#define glUnmapBuffer slrr_glUnmapBuffer
#define glCheckFramebufferStatus slrr_glCheckFramebufferStatus
#define glCompileShader slrr_glCompileShader
#define glCompressedTexImage2D slrr_glCompressedTexImage2D
#define glCreateProgram slrr_glCreateProgram
#define glCreateShader slrr_glCreateShader
#define glDeleteBuffers slrr_glDeleteBuffers
#define glDeleteFramebuffers slrr_glDeleteFramebuffers
#define glDeleteProgram slrr_glDeleteProgram
#define glDeleteRenderbuffers slrr_glDeleteRenderbuffers
#define glDeleteShader slrr_glDeleteShader
#define glDeleteVertexArrays slrr_glDeleteVertexArrays
#define glDisableVertexAttribArray slrr_glDisableVertexAttribArray
#define glEnableVertexAttribArray slrr_glEnableVertexAttribArray
#define glFramebufferRenderbuffer slrr_glFramebufferRenderbuffer
#define glFramebufferTexture2D slrr_glFramebufferTexture2D
#define glGenBuffers slrr_glGenBuffers
#define glGenFramebuffers slrr_glGenFramebuffers
#define glGenerateMipmap slrr_glGenerateMipmap
#define glGenRenderbuffers slrr_glGenRenderbuffers
#define glGenVertexArrays slrr_glGenVertexArrays
#define glGetProgramInfoLog slrr_glGetProgramInfoLog
#define glGetProgramiv slrr_glGetProgramiv
#define glGetShaderInfoLog slrr_glGetShaderInfoLog
#define glGetShaderiv slrr_glGetShaderiv
#define glGetStringi slrr_glGetStringi
#define glGetUniformLocation slrr_glGetUniformLocation
#define glLinkProgram slrr_glLinkProgram
#define glRenderbufferStorage slrr_glRenderbufferStorage
#define glShaderSource slrr_glShaderSource
#define glUniform1f slrr_glUniform1f
#define glUniform1fv slrr_glUniform1fv
#define glUniform1i slrr_glUniform1i
#define glUniform3fv slrr_glUniform3fv
#define glUniformMatrix4fv slrr_glUniformMatrix4fv
#define glUseProgram slrr_glUseProgram
#define glVertexAttribPointer slrr_glVertexAttribPointer
#define glBlitFramebuffer slrr_glBlitFramebuffer
#define glDrawElementsInstanced slrr_glDrawElementsInstanced
#define glVertexAttribDivisor slrr_glVertexAttribDivisor
#define glGenQueries slrr_glGenQueries
#define glBeginQuery slrr_glBeginQuery
#define glEndQuery slrr_glEndQuery
#define glGetQueryObjectuiv slrr_glGetQueryObjectuiv
#define glBlendFuncSeparate slrr_glBlendFuncSeparate
#define glBlendEquationSeparate slrr_glBlendEquationSeparate
#define glBlendColor slrr_glBlendColor
#define glStencilFuncSeparate slrr_glStencilFuncSeparate
#define glStencilOpSeparate slrr_glStencilOpSeparate
#define glGenSamplers slrr_glGenSamplers
#define glBindSampler slrr_glBindSampler
#define glSamplerParameteri slrr_glSamplerParameteri
#define glSamplerParameterf slrr_glSamplerParameterf
#define glSamplerParameterfv slrr_glSamplerParameterfv
#define glUniform4f slrr_glUniform4f
#define glUniform4fv slrr_glUniform4fv
#define glUniformMatrix3fv slrr_glUniformMatrix3fv

#endif
