// Nothing here exists unless a desktop GL build asked for it. The header
// pulls in GL headers, so it must not be reached by a build with no GL at all.
#if defined(SLRR_GL_DESKTOP)
#include "gl_api.h"

#include <cstdio>

#if !defined(_WIN32)
#include <EGL/egl.h>
#endif

extern "C" {

#undef glActiveTexture
PFN_GLACTIVETEXTURE slrr_glActiveTexture = nullptr;
#undef glAttachShader
PFN_GLATTACHSHADER slrr_glAttachShader = nullptr;
#undef glBindBuffer
PFN_GLBINDBUFFER slrr_glBindBuffer = nullptr;
#undef glBindFramebuffer
PFN_GLBINDFRAMEBUFFER slrr_glBindFramebuffer = nullptr;
#undef glBindRenderbuffer
PFN_GLBINDRENDERBUFFER slrr_glBindRenderbuffer = nullptr;
#undef glBindVertexArray
PFN_GLBINDVERTEXARRAY slrr_glBindVertexArray = nullptr;
#undef glBufferData
PFN_GLBUFFERDATA slrr_glBufferData = nullptr;
#undef glBufferSubData
PFN_GLBUFFERSUBDATA slrr_glBufferSubData = nullptr;
#undef glMapBufferRange
PFN_GLMAPBUFFERRANGE slrr_glMapBufferRange = nullptr;
#undef glUnmapBuffer
PFN_GLUNMAPBUFFER slrr_glUnmapBuffer = nullptr;
#undef glCheckFramebufferStatus
PFN_GLCHECKFRAMEBUFFERSTATUS slrr_glCheckFramebufferStatus = nullptr;
#undef glCompileShader
PFN_GLCOMPILESHADER slrr_glCompileShader = nullptr;
#undef glCompressedTexImage2D
PFN_GLCOMPRESSEDTEXIMAGE2D slrr_glCompressedTexImage2D = nullptr;
#undef glCreateProgram
PFN_GLCREATEPROGRAM slrr_glCreateProgram = nullptr;
#undef glCreateShader
PFN_GLCREATESHADER slrr_glCreateShader = nullptr;
#undef glDeleteBuffers
PFN_GLDELETEBUFFERS slrr_glDeleteBuffers = nullptr;
#undef glDeleteFramebuffers
PFN_GLDELETEFRAMEBUFFERS slrr_glDeleteFramebuffers = nullptr;
#undef glDeleteProgram
PFN_GLDELETEPROGRAM slrr_glDeleteProgram = nullptr;
#undef glDeleteRenderbuffers
PFN_GLDELETERENDERBUFFERS slrr_glDeleteRenderbuffers = nullptr;
#undef glDeleteShader
PFN_GLDELETESHADER slrr_glDeleteShader = nullptr;
#undef glDeleteVertexArrays
PFN_GLDELETEVERTEXARRAYS slrr_glDeleteVertexArrays = nullptr;
#undef glDisableVertexAttribArray
PFN_GLDISABLEVERTEXATTRIBARRAY slrr_glDisableVertexAttribArray = nullptr;
#undef glEnableVertexAttribArray
PFN_GLENABLEVERTEXATTRIBARRAY slrr_glEnableVertexAttribArray = nullptr;
#undef glFramebufferRenderbuffer
PFN_GLFRAMEBUFFERRENDERBUFFER slrr_glFramebufferRenderbuffer = nullptr;
#undef glFramebufferTexture2D
PFN_GLFRAMEBUFFERTEXTURE2D slrr_glFramebufferTexture2D = nullptr;
#undef glGenBuffers
PFN_GLGENBUFFERS slrr_glGenBuffers = nullptr;
#undef glGenFramebuffers
#undef glGenerateMipmap
PFN_GLGENFRAMEBUFFERS slrr_glGenFramebuffers = nullptr;
PFN_GLGENERATEMIPMAP slrr_glGenerateMipmap = nullptr;
#undef glGenRenderbuffers
PFN_GLGENRENDERBUFFERS slrr_glGenRenderbuffers = nullptr;
#undef glGenVertexArrays
PFN_GLGENVERTEXARRAYS slrr_glGenVertexArrays = nullptr;
#undef glGetProgramInfoLog
PFN_GLGETPROGRAMINFOLOG slrr_glGetProgramInfoLog = nullptr;
#undef glGetProgramiv
PFN_GLGETPROGRAMIV slrr_glGetProgramiv = nullptr;
#undef glGetShaderInfoLog
PFN_GLGETSHADERINFOLOG slrr_glGetShaderInfoLog = nullptr;
#undef glGetShaderiv
PFN_GLGETSHADERIV slrr_glGetShaderiv = nullptr;
#undef glGetStringi
PFN_GLGETSTRINGI slrr_glGetStringi = nullptr;
#undef glGetUniformLocation
PFN_GLGETUNIFORMLOCATION slrr_glGetUniformLocation = nullptr;
#undef glLinkProgram
PFN_GLLINKPROGRAM slrr_glLinkProgram = nullptr;
#undef glRenderbufferStorage
PFN_GLRENDERBUFFERSTORAGE slrr_glRenderbufferStorage = nullptr;
#undef glShaderSource
PFN_GLSHADERSOURCE slrr_glShaderSource = nullptr;
#undef glUniform1f
PFN_GLUNIFORM1F slrr_glUniform1f = nullptr;
#undef glUniform1fv
PFN_GLUNIFORM1FV slrr_glUniform1fv = nullptr;
#undef glUniform1i
PFN_GLUNIFORM1I slrr_glUniform1i = nullptr;
#undef glUniform3fv
PFN_GLUNIFORM3FV slrr_glUniform3fv = nullptr;
#undef glUniformMatrix4fv
PFN_GLUNIFORMMATRIX4FV slrr_glUniformMatrix4fv = nullptr;
#undef glUseProgram
PFN_GLUSEPROGRAM slrr_glUseProgram = nullptr;
#undef glVertexAttribPointer
PFN_GLVERTEXATTRIBPOINTER slrr_glVertexAttribPointer = nullptr;
#undef glBlitFramebuffer
PFN_GLBLITFRAMEBUFFER slrr_glBlitFramebuffer = nullptr;
#undef glDrawElementsInstanced
PFN_GLDRAWELEMENTSINSTANCED slrr_glDrawElementsInstanced = nullptr;
#undef glVertexAttribDivisor
PFN_GLVERTEXATTRIBDIVISOR slrr_glVertexAttribDivisor = nullptr;
#undef glGenQueries
PFN_GLGENQUERIES slrr_glGenQueries = nullptr;
#undef glBeginQuery
PFN_GLBEGINQUERY slrr_glBeginQuery = nullptr;
#undef glEndQuery
PFN_GLENDQUERY slrr_glEndQuery = nullptr;
#undef glGetQueryObjectuiv
PFN_GLGETQUERYOBJECTUIV slrr_glGetQueryObjectuiv = nullptr;
#undef glBlendFuncSeparate
PFN_GLBLENDFUNCSEPARATE slrr_glBlendFuncSeparate = nullptr;
#undef glBlendEquationSeparate
PFN_GLBLENDEQUATIONSEPARATE slrr_glBlendEquationSeparate = nullptr;
#undef glBlendColor
PFN_GLBLENDCOLOR slrr_glBlendColor = nullptr;
#undef glStencilFuncSeparate
PFN_GLSTENCILFUNCSEPARATE slrr_glStencilFuncSeparate = nullptr;
#undef glStencilOpSeparate
PFN_GLSTENCILOPSEPARATE slrr_glStencilOpSeparate = nullptr;
#undef glGenSamplers
PFN_GLGENSAMPLERS slrr_glGenSamplers = nullptr;
#undef glBindSampler
PFN_GLBINDSAMPLER slrr_glBindSampler = nullptr;
#undef glSamplerParameteri
PFN_GLSAMPLERPARAMETERI slrr_glSamplerParameteri = nullptr;
#undef glSamplerParameterf
PFN_GLSAMPLERPARAMETERF slrr_glSamplerParameterf = nullptr;
#undef glSamplerParameterfv
PFN_GLSAMPLERPARAMETERFV slrr_glSamplerParameterfv = nullptr;
#undef glUniform4f
PFN_GLUNIFORM4F slrr_glUniform4f = nullptr;
#undef glUniform4fv
PFN_GLUNIFORM4FV slrr_glUniform4fv = nullptr;
#undef glUniformMatrix3fv
PFN_GLUNIFORMMATRIX3FV slrr_glUniformMatrix3fv = nullptr;

}

namespace {

// Where a name comes from differs by platform, and on Windows it differs by
// FUNCTION: wglGetProcAddress returns null for anything that was already in
// GL 1.1, so those have to come out of opengl32.dll directly. Getting this
// wrong gives a null pointer for something that was there all along.
void* loadOne(const char* name) {
#if defined(_WIN32)
    void* p = (void*)wglGetProcAddress(name);
    // Some drivers return these sentinels instead of null.
    if (p == nullptr || p == (void*)0x1 || p == (void*)0x2 ||
        p == (void*)0x3 || p == (void*)-1) {
        static HMODULE gl = LoadLibraryA("opengl32.dll");
        p = gl ? (void*)GetProcAddress(gl, name) : nullptr;
    }
    return p;
#else
    return (void*)eglGetProcAddress(name);
#endif
}

} // namespace

bool slrrGlLoad() {
    bool ok = true;
    const char* missing = nullptr;
    slrr_glActiveTexture = (PFN_GLACTIVETEXTURE)loadOne("glActiveTexture");
    if (!slrr_glActiveTexture) { ok = false; if (!missing) missing = "glActiveTexture"; }
    slrr_glAttachShader = (PFN_GLATTACHSHADER)loadOne("glAttachShader");
    if (!slrr_glAttachShader) { ok = false; if (!missing) missing = "glAttachShader"; }
    slrr_glBindBuffer = (PFN_GLBINDBUFFER)loadOne("glBindBuffer");
    if (!slrr_glBindBuffer) { ok = false; if (!missing) missing = "glBindBuffer"; }
    slrr_glBindFramebuffer = (PFN_GLBINDFRAMEBUFFER)loadOne("glBindFramebuffer");
    if (!slrr_glBindFramebuffer) { ok = false; if (!missing) missing = "glBindFramebuffer"; }
    slrr_glBindRenderbuffer = (PFN_GLBINDRENDERBUFFER)loadOne("glBindRenderbuffer");
    if (!slrr_glBindRenderbuffer) { ok = false; if (!missing) missing = "glBindRenderbuffer"; }
    slrr_glBindVertexArray = (PFN_GLBINDVERTEXARRAY)loadOne("glBindVertexArray");
    if (!slrr_glBindVertexArray) { ok = false; if (!missing) missing = "glBindVertexArray"; }
    slrr_glBufferData = (PFN_GLBUFFERDATA)loadOne("glBufferData");
    if (!slrr_glBufferData) { ok = false; if (!missing) missing = "glBufferData"; }
    slrr_glBufferSubData = (PFN_GLBUFFERSUBDATA)loadOne("glBufferSubData");
    if (!slrr_glBufferSubData) { ok = false; if (!missing) missing = "glBufferSubData"; }
    // (optional: without them, every partial buffer update is a glBufferSubData)
    slrr_glMapBufferRange = (PFN_GLMAPBUFFERRANGE)loadOne("glMapBufferRange");
    slrr_glUnmapBuffer = (PFN_GLUNMAPBUFFER)loadOne("glUnmapBuffer");
    slrr_glCheckFramebufferStatus = (PFN_GLCHECKFRAMEBUFFERSTATUS)loadOne("glCheckFramebufferStatus");
    if (!slrr_glCheckFramebufferStatus) { ok = false; if (!missing) missing = "glCheckFramebufferStatus"; }
    slrr_glCompileShader = (PFN_GLCOMPILESHADER)loadOne("glCompileShader");
    if (!slrr_glCompileShader) { ok = false; if (!missing) missing = "glCompileShader"; }
    slrr_glCompressedTexImage2D = (PFN_GLCOMPRESSEDTEXIMAGE2D)loadOne("glCompressedTexImage2D");
    if (!slrr_glCompressedTexImage2D) { ok = false; if (!missing) missing = "glCompressedTexImage2D"; }
    slrr_glCreateProgram = (PFN_GLCREATEPROGRAM)loadOne("glCreateProgram");
    if (!slrr_glCreateProgram) { ok = false; if (!missing) missing = "glCreateProgram"; }
    slrr_glCreateShader = (PFN_GLCREATESHADER)loadOne("glCreateShader");
    if (!slrr_glCreateShader) { ok = false; if (!missing) missing = "glCreateShader"; }
    slrr_glDeleteBuffers = (PFN_GLDELETEBUFFERS)loadOne("glDeleteBuffers");
    if (!slrr_glDeleteBuffers) { ok = false; if (!missing) missing = "glDeleteBuffers"; }
    slrr_glDeleteFramebuffers = (PFN_GLDELETEFRAMEBUFFERS)loadOne("glDeleteFramebuffers");
    if (!slrr_glDeleteFramebuffers) { ok = false; if (!missing) missing = "glDeleteFramebuffers"; }
    slrr_glDeleteProgram = (PFN_GLDELETEPROGRAM)loadOne("glDeleteProgram");
    if (!slrr_glDeleteProgram) { ok = false; if (!missing) missing = "glDeleteProgram"; }
    slrr_glDeleteRenderbuffers = (PFN_GLDELETERENDERBUFFERS)loadOne("glDeleteRenderbuffers");
    if (!slrr_glDeleteRenderbuffers) { ok = false; if (!missing) missing = "glDeleteRenderbuffers"; }
    slrr_glDeleteShader = (PFN_GLDELETESHADER)loadOne("glDeleteShader");
    if (!slrr_glDeleteShader) { ok = false; if (!missing) missing = "glDeleteShader"; }
    slrr_glDeleteVertexArrays = (PFN_GLDELETEVERTEXARRAYS)loadOne("glDeleteVertexArrays");
    if (!slrr_glDeleteVertexArrays) { ok = false; if (!missing) missing = "glDeleteVertexArrays"; }
    slrr_glDisableVertexAttribArray = (PFN_GLDISABLEVERTEXATTRIBARRAY)loadOne("glDisableVertexAttribArray");
    if (!slrr_glDisableVertexAttribArray) { ok = false; if (!missing) missing = "glDisableVertexAttribArray"; }
    slrr_glEnableVertexAttribArray = (PFN_GLENABLEVERTEXATTRIBARRAY)loadOne("glEnableVertexAttribArray");
    if (!slrr_glEnableVertexAttribArray) { ok = false; if (!missing) missing = "glEnableVertexAttribArray"; }
    slrr_glFramebufferRenderbuffer = (PFN_GLFRAMEBUFFERRENDERBUFFER)loadOne("glFramebufferRenderbuffer");
    if (!slrr_glFramebufferRenderbuffer) { ok = false; if (!missing) missing = "glFramebufferRenderbuffer"; }
    slrr_glFramebufferTexture2D = (PFN_GLFRAMEBUFFERTEXTURE2D)loadOne("glFramebufferTexture2D");
    if (!slrr_glFramebufferTexture2D) { ok = false; if (!missing) missing = "glFramebufferTexture2D"; }
    slrr_glGenBuffers = (PFN_GLGENBUFFERS)loadOne("glGenBuffers");
    if (!slrr_glGenBuffers) { ok = false; if (!missing) missing = "glGenBuffers"; }
    slrr_glGenFramebuffers = (PFN_GLGENFRAMEBUFFERS)loadOne("glGenFramebuffers");
    slrr_glGenerateMipmap = (PFN_GLGENERATEMIPMAP)loadOne("glGenerateMipmap");
    if (!slrr_glGenFramebuffers) { ok = false; if (!missing) missing = "glGenFramebuffers"; }
    if (!slrr_glGenerateMipmap) { ok = false; if (!missing) missing = "glGenerateMipmap"; }
    slrr_glGenRenderbuffers = (PFN_GLGENRENDERBUFFERS)loadOne("glGenRenderbuffers");
    if (!slrr_glGenRenderbuffers) { ok = false; if (!missing) missing = "glGenRenderbuffers"; }
    slrr_glGenVertexArrays = (PFN_GLGENVERTEXARRAYS)loadOne("glGenVertexArrays");
    if (!slrr_glGenVertexArrays) { ok = false; if (!missing) missing = "glGenVertexArrays"; }
    slrr_glGetProgramInfoLog = (PFN_GLGETPROGRAMINFOLOG)loadOne("glGetProgramInfoLog");
    if (!slrr_glGetProgramInfoLog) { ok = false; if (!missing) missing = "glGetProgramInfoLog"; }
    slrr_glGetProgramiv = (PFN_GLGETPROGRAMIV)loadOne("glGetProgramiv");
    if (!slrr_glGetProgramiv) { ok = false; if (!missing) missing = "glGetProgramiv"; }
    slrr_glGetShaderInfoLog = (PFN_GLGETSHADERINFOLOG)loadOne("glGetShaderInfoLog");
    if (!slrr_glGetShaderInfoLog) { ok = false; if (!missing) missing = "glGetShaderInfoLog"; }
    slrr_glGetShaderiv = (PFN_GLGETSHADERIV)loadOne("glGetShaderiv");
    if (!slrr_glGetShaderiv) { ok = false; if (!missing) missing = "glGetShaderiv"; }
    slrr_glGetStringi = (PFN_GLGETSTRINGI)loadOne("glGetStringi");
    if (!slrr_glGetStringi) { ok = false; if (!missing) missing = "glGetStringi"; }
    slrr_glGetUniformLocation = (PFN_GLGETUNIFORMLOCATION)loadOne("glGetUniformLocation");
    if (!slrr_glGetUniformLocation) { ok = false; if (!missing) missing = "glGetUniformLocation"; }
    slrr_glLinkProgram = (PFN_GLLINKPROGRAM)loadOne("glLinkProgram");
    if (!slrr_glLinkProgram) { ok = false; if (!missing) missing = "glLinkProgram"; }
    slrr_glRenderbufferStorage = (PFN_GLRENDERBUFFERSTORAGE)loadOne("glRenderbufferStorage");
    if (!slrr_glRenderbufferStorage) { ok = false; if (!missing) missing = "glRenderbufferStorage"; }
    slrr_glShaderSource = (PFN_GLSHADERSOURCE)loadOne("glShaderSource");
    if (!slrr_glShaderSource) { ok = false; if (!missing) missing = "glShaderSource"; }
    slrr_glUniform1f = (PFN_GLUNIFORM1F)loadOne("glUniform1f");
    if (!slrr_glUniform1f) { ok = false; if (!missing) missing = "glUniform1f"; }
    slrr_glUniform1fv = (PFN_GLUNIFORM1FV)loadOne("glUniform1fv");
    if (!slrr_glUniform1fv) { ok = false; if (!missing) missing = "glUniform1fv"; }
    slrr_glUniform1i = (PFN_GLUNIFORM1I)loadOne("glUniform1i");
    if (!slrr_glUniform1i) { ok = false; if (!missing) missing = "glUniform1i"; }
    slrr_glUniform3fv = (PFN_GLUNIFORM3FV)loadOne("glUniform3fv");
    if (!slrr_glUniform3fv) { ok = false; if (!missing) missing = "glUniform3fv"; }
    slrr_glUniformMatrix4fv = (PFN_GLUNIFORMMATRIX4FV)loadOne("glUniformMatrix4fv");
    if (!slrr_glUniformMatrix4fv) { ok = false; if (!missing) missing = "glUniformMatrix4fv"; }
    slrr_glUseProgram = (PFN_GLUSEPROGRAM)loadOne("glUseProgram");
    if (!slrr_glUseProgram) { ok = false; if (!missing) missing = "glUseProgram"; }
    slrr_glVertexAttribPointer = (PFN_GLVERTEXATTRIBPOINTER)loadOne("glVertexAttribPointer");
    if (!slrr_glVertexAttribPointer) { ok = false; if (!missing) missing = "glVertexAttribPointer"; }
    slrr_glBlendFuncSeparate = (PFN_GLBLENDFUNCSEPARATE)loadOne("glBlendFuncSeparate");
    if (!slrr_glBlendFuncSeparate) { ok = false; if (!missing) missing = "glBlendFuncSeparate"; }
    slrr_glBlendEquationSeparate = (PFN_GLBLENDEQUATIONSEPARATE)loadOne("glBlendEquationSeparate");
    if (!slrr_glBlendEquationSeparate) { ok = false; if (!missing) missing = "glBlendEquationSeparate"; }
    slrr_glBlendColor = (PFN_GLBLENDCOLOR)loadOne("glBlendColor");
    if (!slrr_glBlendColor) { ok = false; if (!missing) missing = "glBlendColor"; }
    slrr_glStencilFuncSeparate = (PFN_GLSTENCILFUNCSEPARATE)loadOne("glStencilFuncSeparate");
    if (!slrr_glStencilFuncSeparate) { ok = false; if (!missing) missing = "glStencilFuncSeparate"; }
    slrr_glStencilOpSeparate = (PFN_GLSTENCILOPSEPARATE)loadOne("glStencilOpSeparate");
    if (!slrr_glStencilOpSeparate) { ok = false; if (!missing) missing = "glStencilOpSeparate"; }
    slrr_glGenSamplers = (PFN_GLGENSAMPLERS)loadOne("glGenSamplers");
    if (!slrr_glGenSamplers) { ok = false; if (!missing) missing = "glGenSamplers"; }
    slrr_glBindSampler = (PFN_GLBINDSAMPLER)loadOne("glBindSampler");
    if (!slrr_glBindSampler) { ok = false; if (!missing) missing = "glBindSampler"; }
    slrr_glSamplerParameteri = (PFN_GLSAMPLERPARAMETERI)loadOne("glSamplerParameteri");
    if (!slrr_glSamplerParameteri) { ok = false; if (!missing) missing = "glSamplerParameteri"; }
    slrr_glSamplerParameterf = (PFN_GLSAMPLERPARAMETERF)loadOne("glSamplerParameterf");
    if (!slrr_glSamplerParameterf) { ok = false; if (!missing) missing = "glSamplerParameterf"; }
    slrr_glSamplerParameterfv = (PFN_GLSAMPLERPARAMETERFV)loadOne("glSamplerParameterfv");
    if (!slrr_glSamplerParameterfv) { ok = false; if (!missing) missing = "glSamplerParameterfv"; }
    slrr_glUniform4f = (PFN_GLUNIFORM4F)loadOne("glUniform4f");
    if (!slrr_glUniform4f) { ok = false; if (!missing) missing = "glUniform4f"; }
    slrr_glUniform4fv = (PFN_GLUNIFORM4FV)loadOne("glUniform4fv");
    if (!slrr_glUniform4fv) { ok = false; if (!missing) missing = "glUniform4fv"; }
    slrr_glUniformMatrix3fv = (PFN_GLUNIFORMMATRIX3FV)loadOne("glUniformMatrix3fv");
    if (!slrr_glUniformMatrix3fv) { ok = false; if (!missing) missing = "glUniformMatrix3fv"; }
    slrr_glGenQueries = (PFN_GLGENQUERIES)loadOne("glGenQueries");
    if (!slrr_glGenQueries) { ok = false; if (!missing) missing = "glGenQueries"; }
    slrr_glBeginQuery = (PFN_GLBEGINQUERY)loadOne("glBeginQuery");
    if (!slrr_glBeginQuery) { ok = false; if (!missing) missing = "glBeginQuery"; }
    slrr_glEndQuery = (PFN_GLENDQUERY)loadOne("glEndQuery");
    if (!slrr_glEndQuery) { ok = false; if (!missing) missing = "glEndQuery"; }
    slrr_glGetQueryObjectuiv = (PFN_GLGETQUERYOBJECTUIV)loadOne("glGetQueryObjectuiv");
    if (!slrr_glGetQueryObjectuiv) { ok = false; if (!missing) missing = "glGetQueryObjectuiv"; }
    slrr_glBlitFramebuffer = (PFN_GLBLITFRAMEBUFFER)loadOne("glBlitFramebuffer");
    // (optional: the city's props are drawn instanced when they are there)
    slrr_glDrawElementsInstanced = (PFN_GLDRAWELEMENTSINSTANCED)loadOne("glDrawElementsInstanced");
    slrr_glVertexAttribDivisor = (PFN_GLVERTEXATTRIBDIVISOR)loadOne("glVertexAttribDivisor");
    if (!slrr_glBlitFramebuffer) { ok = false; if (!missing) missing = "glBlitFramebuffer"; }
    if (!ok)
        std::fprintf(stderr, "[gl] driver is missing %s (and possibly more)\n",
                     missing ? missing : "?");
    return ok;
}

#endif
