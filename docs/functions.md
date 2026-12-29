# What is implemented

128 functions. A function that is not listed does not exist. A program that links against the `gl*` symbols then fails
to link; one that looks functions up at run time (GLAD, `SDL_GL_GetProcAddress`) gets null and **crashes at its first
call**, possibly far into a game (see [pitfalls](pitfalls.md#functions-looked-up-at-run-time)).

## State
`glGetError`, `glGetString`, `glGetStringi`, `glGetIntegerv`, `glGetFloatv`, `glPixelStorei`, `glEnable`, `glDisable`, `glBlendFunc`, `glBlendFuncSeparate`, `glDepthFunc`, `glDepthMask`, `glDepthRangef`, `glCullFace`, `glFrontFace`, `glColorMask`, `glPolygonOffset`, `glViewport`, `glScissor`, `glClearColor`, `glClearDepthf`, `glClear`, `glClearBufferfv`, `glFinish`, `glFlush`, `glDrawBuffer` (does nothing), `glStencilFunc`, `glStencilOp`, `glStencilMask`, `glClearStencil` (all four do nothing)

## Buffers and vertex input
`glVertexAttrib1f`, `glVertexAttrib4f`, `glGenBuffers`, `glDeleteBuffers`, `glBindBuffer`, `glBindBufferBase`, `glBufferData`, `glBufferSubData`, `glMapBufferRange`, `glUnmapBuffer`, `glGenVertexArrays`, `glDeleteVertexArrays`, `glBindVertexArray`, `glEnableVertexAttribArray`, `glDisableVertexAttribArray`, `glVertexAttribPointer`, `glVertexAttribIPointer` (32-bit integers only), `glVertexAttribDivisor`

## Textures and samplers
`glGenTextures`, `glDeleteTextures`, `glActiveTexture`, `glBindTexture`, `glTexParameteri`, `glTexParameterf`, `glTexImage2D`, `glGenerateMipmap`, `glTexStorage2D`, `glTexSubImage2D`, `glCompressedTexSubImage2D`, `glTexStorage3D` and `glTexSubImage3D` (2D arrays only, unsigned bytes), `glGenSamplers`, `glDeleteSamplers`, `glBindSampler`, `glSamplerParameteri`, `glSamplerParameterf`

## Framebuffers
`glGenRenderbuffers`, `glDeleteRenderbuffers`, `glBindRenderbuffer`, `glRenderbufferStorage`, `glRenderbufferStorageMultisample`, `glGenFramebuffers`, `glDeleteFramebuffers`, `glBindFramebuffer`, `glFramebufferTexture2D`, `glFramebufferTextureLayer`, `glFramebufferRenderbuffer`, `glCheckFramebufferStatus`, `glDrawBuffers`, `glReadBuffer`, `glInvalidateFramebuffer`, `glBlitFramebuffer`, `glReadPixels`

## Shaders and uniforms
`glCreateShader`, `glDeleteShader`, `glShaderSource`, `glCompileShader`, `glGetShaderiv`, `glGetShaderInfoLog`, `glGetShaderSource`, `glCreateProgram`, `glDeleteProgram`, `glAttachShader`, `glDetachShader`, `glGetShaderPrecisionFormat`, `glBindAttribLocation`, `glLinkProgram`, `glGetProgramiv`, `glGetProgramInfoLog`, `glProgramBinary`, `glGetProgramBinary`, `glMaxShaderCompilerThreadsKHR`, `glUseProgram`, `glGetUniformLocation`, `glGetUniformBlockIndex`, `glUniformBlockBinding`, `glUniform1i`, `glUniform1ui`, `glUniform1f`, `glUniform2i`, `glUniform4i`, `glUniform2f`, `glUniform3f`, `glUniform4f`, `glUniform1fv`, `glUniform3fv`, `glUniform4fv`, `glUniformMatrix3fv`, `glUniformMatrix4fv`

## Drawing and sync
`glDrawArrays`, `glDrawElements`, `glDrawRangeElements`, `glDrawElementsInstanced`, `glDrawElementsBaseVertexOES`, `glFenceSync`, `glClientWaitSync`, `glWaitSync` (does nothing), `glDeleteSync`

## Texture and renderbuffer formats
RGBA8 (RGB8, RGB565, RGBA4 and RGB5_A1 are stored as RGBA8), R8, RG8, R16F, R32F, RGBA16F, RGBA32F, R11F_G11F_B10F, RGB10_A2, DXT1/3/5, and the depth formats
DEPTH_COMPONENT16/24/32F and DEPTH24_STENCIL8 (DEPTH32F_STENCIL8 too; all stored as 32-bit float depth, **without stencil**). Framebuffer 0 has a depth buffer.

`glTexImage2D`: 2D only, unsigned bytes, RGBA, BGRA, RGB, luminance, luminance-alpha or alpha, all stored as 8-bit
RGBA/BGRA. Level 0 of red, red-green and half-float images is kept in its own format, with no mip chain. Level 0 allocates a full mip chain; sampling stops at the last level you uploaded or generated.

## Shaders
GLSL ES 3.00 vertex and fragment shaders; `sampler2D` and `samplerCube` only; uniform blocks.

## Missing or partial
- No multisampling (`GL_MAX_SAMPLES` is 0), stencil, transform feedback, queries, 3D or array textures, the fixed pipeline, and
  many `glUniform*` variants.
- `glReadPixels`: RGBA, unsigned byte, from RGBA8 only.
- `GL_KHR_parallel_shader_compile` is advertised but a link blocks.
- Program binaries are not supported (`glGetProgramBinary` returns nothing).
- Error reporting is minimal: correct programs are assumed.

`glReadPixels`: RGBA bytes, RGB 565 or float depth, into memory or a pixel pack buffer.

## Shaders
Besides GLSL ES 3.00: `sampler2DArray`, `layout(location = N)` on vertex inputs and `noperspective`.

