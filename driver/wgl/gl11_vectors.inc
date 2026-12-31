// Fixed-size pointer arguments and their exact element counts. The suffix
// gives the number of scalar arguments before the final pointer.
#ifdef GL11_ENTRY
#define GL11_IN0(name, ...) GL11_ENTRY(name)
#define GL11_IN1(name, ...) GL11_ENTRY(name)
#define GL11_IN2(name, ...) GL11_ENTRY(name)
#define GL11_OUT1(name, ...) GL11_ENTRY(name)
#define GL11_OUT2(name, ...) GL11_ENTRY(name)
#define GL11_OUT3(name, ...) GL11_ENTRY(name)
#endif

GL11_IN0(LoadMatrixf, GLfloat, 16)
GL11_IN0(LoadMatrixd, GLdouble, 16)
GL11_IN0(MultMatrixf, GLfloat, 16)
GL11_IN0(MultMatrixd, GLdouble, 16)
GL11_IN1(ClipPlane, GLdouble, 4)
GL11_IN1(Fogfv, GLfloat, pname == GL_FOG_COLOR ? 4 : 1)
GL11_IN1(Fogiv, GLint, pname == GL_FOG_COLOR ? 4 : 1)
GL11_IN1(LightModelfv, GLfloat, pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1)
GL11_IN1(LightModeliv, GLint, pname == GL_LIGHT_MODEL_AMBIENT ? 4 : 1)
GL11_IN2(Lightfv, GLfloat, light_size(pname))
GL11_IN2(Lightiv, GLint, light_size(pname))
GL11_IN2(Materialfv, GLfloat, material_size(pname))
GL11_IN2(Materialiv, GLint, material_size(pname))
GL11_IN2(TexEnvfv, GLfloat, pname == GL_TEXTURE_ENV_COLOR ? 4 : 1)
GL11_IN2(TexEnviv, GLint, pname == GL_TEXTURE_ENV_COLOR ? 4 : 1)
GL11_IN2(TexGendv, GLdouble, texgen_size(pname))
GL11_IN2(TexGenfv, GLfloat, texgen_size(pname))
GL11_IN2(TexGeniv, GLint, texgen_size(pname))
GL11_IN2(TexParameterfv, GLfloat, texture_parameter_bytes(pname) / sizeof(GLfloat))
GL11_IN2(TexParameteriv, GLint, texture_parameter_bytes(pname) / sizeof(GLint))

GL11_OUT1(GetClipPlane, GLdouble, 4)
GL11_OUT2(GetLightfv, GLfloat, light_size(pname))
GL11_OUT2(GetLightiv, GLint, light_size(pname))
GL11_OUT2(GetMaterialfv, GLfloat, material_size(pname))
GL11_OUT2(GetMaterialiv, GLint, material_size(pname))
GL11_OUT2(GetTexEnvfv, GLfloat, pname == GL_TEXTURE_ENV_COLOR ? 4 : 1)
GL11_OUT2(GetTexEnviv, GLint, pname == GL_TEXTURE_ENV_COLOR ? 4 : 1)
GL11_OUT2(GetTexGendv, GLdouble, texgen_size(pname))
GL11_OUT2(GetTexGenfv, GLfloat, texgen_size(pname))
GL11_OUT2(GetTexGeniv, GLint, texgen_size(pname))
GL11_OUT2(GetTexParameterfv, GLfloat, texture_parameter_bytes(pname) / sizeof(GLfloat))
GL11_OUT2(GetTexParameteriv, GLint, texture_parameter_bytes(pname) / sizeof(GLint))
GL11_OUT3(GetTexLevelParameterfv, GLfloat, 1)
GL11_OUT3(GetTexLevelParameteriv, GLint, 1)

#undef GL11_ENTRY
#undef GL11_IN0
#undef GL11_IN1
#undef GL11_IN2
#undef GL11_OUT1
#undef GL11_OUT2
#undef GL11_OUT3
