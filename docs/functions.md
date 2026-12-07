# What is implemented

104 functions. A function that is not listed does not exist, so a program that needs it fails to link.

## State
`glGetError`, `glGetString`, `glGetIntegerv`, `glGetFloatv`, `glPixelStorei`, `glEnable`, `glDisable`, `glBlendFunc`, `glBlendFuncSeparate`, `glDepthFunc`, `glDepthMask`, `glDepthRangef`, `glCullFace`, `glColorMask`, `glPolygonOffset`, `glViewport`, `glScissor`, `glClearColor`, `glClearDepthf`, `glClear`, `glClearBufferfv`

## Buffers and vertex input
`glVertexAttrib4f`, `glGenBuffers`, `glDeleteBuffers`, `glBindBuffer`, `glBindBufferBase`, `glBufferData`, `glBufferSubData`, `glMapBufferRange`, `glUnmapBuffer`, `glGenVertexArrays`, `glDeleteVertexArrays`, `glBindVertexArray`, `glEnableVertexAttribArray`, `glDisableVertexAttribArray`, `glVertexAttribPointer`, `glVertexAttribDivisor`

## Textures and samplers
`glGenTextures`, `glDeleteTextures`, `glActiveTexture`, `glBindTexture`, `glTexParameteri`, `glTexStorage2D`, `glTexSubImage2D`, `glCompressedTexSubImage2D`, `glGenSamplers`, `glDeleteSamplers`, `glBindSampler`, `glSamplerParameteri`, `glSamplerParameterf`

## Framebuffers
`glGenRenderbuffers`, `glDeleteRenderbuffers`, `glBindRenderbuffer`, `glRenderbufferStorage`, `glRenderbufferStorageMultisample`, `glGenFramebuffers`, `glDeleteFramebuffers`, `glBindFramebuffer`, `glFramebufferTexture2D`, `glFramebufferRenderbuffer`, `glCheckFramebufferStatus`, `glDrawBuffers`, `glReadBuffer`, `glInvalidateFramebuffer`, `glBlitFramebuffer`, `glReadPixels`

## Shaders and uniforms
`glCreateShader`, `glDeleteShader`, `glShaderSource`, `glCompileShader`, `glGetShaderiv`, `glGetShaderInfoLog`, `glGetShaderSource`, `glCreateProgram`, `glDeleteProgram`, `glAttachShader`, `glBindAttribLocation`, `glLinkProgram`, `glGetProgramiv`, `glGetProgramInfoLog`, `glProgramBinary`, `glGetProgramBinary`, `glMaxShaderCompilerThreadsKHR`, `glUseProgram`, `glGetUniformLocation`, `glGetUniformBlockIndex`, `glUniformBlockBinding`, `glUniform1i`, `glUniform1ui`, `glUniform1f`, `glUniform2f`, `glUniform4f`, `glUniform3fv`, `glUniform4fv`, `glUniformMatrix3fv`, `glUniformMatrix4fv`

## Drawing and sync
`glDrawArrays`, `glDrawElements`, `glDrawRangeElements`, `glDrawElementsInstanced`, `glDrawElementsBaseVertexOES`, `glFenceSync`, `glClientWaitSync`, `glDeleteSync`

## Texture and renderbuffer formats
RGBA8, RG8, R16F, R32F, RGBA16F, RGBA32F, R11F_G11F_B10F, RGB10_A2, DXT1/3/5, and the depth formats
DEPTH_COMPONENT24/32F and DEPTH24_STENCIL8 (all stored as 32-bit float depth, **without stencil**).

## Shaders
GLSL ES 3.00 vertex and fragment shaders; `sampler2D` and `samplerCube` only; uniform blocks.

## Missing or partial
- No multisampling (`GL_MAX_SAMPLES` is 0), stencil, transform feedback, queries, 3D or array textures, `glTexImage2D`,
  `glGenerateMipmap`, and many `glUniform*` variants.
- `glReadPixels`: RGBA, unsigned byte, from RGBA8 only.
- `GL_KHR_parallel_shader_compile` is advertised but a link blocks.
- Program binaries are not supported (`glGetProgramBinary` returns nothing).
- Error reporting is minimal: correct programs are assumed.
