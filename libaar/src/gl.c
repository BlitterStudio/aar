/*
 * Classic GL entry points. Each one calls the bound aar_gl slot and does
 * nothing (or returns 0) when the slot is past gl->size or NULL.
 *
 * SPDX-License-Identifier: MIT
 */
#include "aar_internal.h"

void glBegin(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Begin) && gl->Begin)
        gl->Begin(mode);
}

void glEnd(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, End) && gl->End)
        gl->End();
}

void glVertex2f(float x, float y)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Vertex2f) && gl->Vertex2f)
        gl->Vertex2f(x, y);
}

void glVertex3f(float x, float y, float z)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Vertex3f) && gl->Vertex3f)
        gl->Vertex3f(x, y, z);
}

void glVertex3fv(const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Vertex3fv) && gl->Vertex3fv)
        gl->Vertex3fv(v);
}

void glTexCoord2f(float s, float t)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexCoord2f) && gl->TexCoord2f)
        gl->TexCoord2f(s, t);
}

void glTexCoord2fv(const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexCoord2fv) && gl->TexCoord2fv)
        gl->TexCoord2fv(v);
}

void glColor3f(float r, float g, float b)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color3f) && gl->Color3f)
        gl->Color3f(r, g, b);
}

void glColor3fv(const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color3fv) && gl->Color3fv)
        gl->Color3fv(v);
}

void glColor3ubv(const uint8_t *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color3ubv) && gl->Color3ubv)
        gl->Color3ubv(v);
}

void glColor4f(float r, float g, float b, float a)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color4f) && gl->Color4f)
        gl->Color4f(r, g, b, a);
}

void glColor4fv(const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color4fv) && gl->Color4fv)
        gl->Color4fv(v);
}

void glColor4ub(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color4ub) && gl->Color4ub)
        gl->Color4ub(r, g, b, a);
}

void glColor4ubv(const uint8_t *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color4ubv) && gl->Color4ubv)
        gl->Color4ubv(v);
}

void glEnable(uint32_t cap)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Enable) && gl->Enable)
        gl->Enable(cap);
}

void glDisable(uint32_t cap)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Disable) && gl->Disable)
        gl->Disable(cap);
}

uint8_t glIsEnabled(uint32_t cap)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, IsEnabled) && gl->IsEnabled)
        return gl->IsEnabled(cap);
    return 0;
}

void glAlphaFunc(uint32_t func, float ref)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, AlphaFunc) && gl->AlphaFunc)
        gl->AlphaFunc(func, ref);
}

void glBlendFunc(uint32_t sfactor, uint32_t dfactor)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, BlendFunc) && gl->BlendFunc)
        gl->BlendFunc(sfactor, dfactor);
}

void glDepthFunc(uint32_t func)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DepthFunc) && gl->DepthFunc)
        gl->DepthFunc(func);
}

void glDepthMask(uint8_t flag)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DepthMask) && gl->DepthMask)
        gl->DepthMask(flag);
}

void glDepthRange(double n, double f)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DepthRange) && gl->DepthRange)
        gl->DepthRange(n, f);
}

void glCullFace(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, CullFace) && gl->CullFace)
        gl->CullFace(mode);
}

void glFrontFace(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, FrontFace) && gl->FrontFace)
        gl->FrontFace(mode);
}

void glShadeModel(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ShadeModel) && gl->ShadeModel)
        gl->ShadeModel(mode);
}

void glPolygonMode(uint32_t face, uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PolygonMode) && gl->PolygonMode)
        gl->PolygonMode(face, mode);
}

void glClear(uint32_t mask)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Clear) && gl->Clear)
        gl->Clear(mask);
}

void glClearColor(float r, float g, float b, float a)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ClearColor) && gl->ClearColor)
        gl->ClearColor(r, g, b, a);
}

void glViewport(int32_t x, int32_t y, int32_t width, int32_t height)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Viewport) && gl->Viewport)
        gl->Viewport(x, y, width, height);
}

void glScissor(int32_t x, int32_t y, int32_t width, int32_t height)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Scissor) && gl->Scissor)
        gl->Scissor(x, y, width, height);
}

void glMatrixMode(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, MatrixMode) && gl->MatrixMode)
        gl->MatrixMode(mode);
}

void glLoadIdentity(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LoadIdentity) && gl->LoadIdentity)
        gl->LoadIdentity();
}

void glLoadMatrixf(const float *m)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LoadMatrixf) && gl->LoadMatrixf)
        gl->LoadMatrixf(m);
}

void glPushMatrix(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PushMatrix) && gl->PushMatrix)
        gl->PushMatrix();
}

void glPopMatrix(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PopMatrix) && gl->PopMatrix)
        gl->PopMatrix();
}

void glRotatef(float angle, float x, float y, float z)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Rotatef) && gl->Rotatef)
        gl->Rotatef(angle, x, y, z);
}

void glTranslatef(float x, float y, float z)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Translatef) && gl->Translatef)
        gl->Translatef(x, y, z);
}

void glScalef(float x, float y, float z)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Scalef) && gl->Scalef)
        gl->Scalef(x, y, z);
}

void glOrtho(double left, double right, double bottom, double top,
             double zNear, double zFar)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Ortho) && gl->Ortho)
        gl->Ortho(left, right, bottom, top, zNear, zFar);
}

void glFrustum(double left, double right, double bottom, double top,
               double zNear, double zFar)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Frustum) && gl->Frustum)
        gl->Frustum(left, right, bottom, top, zNear, zFar);
}

void glTexImage2D(uint32_t target, int32_t level, int32_t internalformat,
                  int32_t width, int32_t height, int32_t border,
                  uint32_t format, uint32_t type, const void *pixels)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexImage2D) && gl->TexImage2D)
        gl->TexImage2D(target, level, internalformat, width, height, border,
                       format, type, pixels);
}

void glTexSubImage2D(uint32_t target, int32_t level, int32_t xoffset,
                     int32_t yoffset, int32_t width, int32_t height,
                     uint32_t format, uint32_t type, const void *pixels)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexSubImage2D) && gl->TexSubImage2D)
        gl->TexSubImage2D(target, level, xoffset, yoffset, width, height,
                          format, type, pixels);
}

void glTexParameteri(uint32_t target, uint32_t pname, int32_t param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexParameteri) && gl->TexParameteri)
        gl->TexParameteri(target, pname, param);
}

void glTexParameterf(uint32_t target, uint32_t pname, float param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexParameterf) && gl->TexParameterf)
        gl->TexParameterf(target, pname, param);
}

void glTexEnvi(uint32_t target, uint32_t pname, int32_t param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexEnvi) && gl->TexEnvi)
        gl->TexEnvi(target, pname, param);
}

void glTexEnvf(uint32_t target, uint32_t pname, float param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexEnvf) && gl->TexEnvf)
        gl->TexEnvf(target, pname, param);
}

void glGenTextures(int32_t n, uint32_t *textures)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GenTextures) && gl->GenTextures)
        gl->GenTextures(n, textures);
}

void glDeleteTextures(int32_t n, const uint32_t *textures)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DeleteTextures) && gl->DeleteTextures)
        gl->DeleteTextures(n, textures);
}

void glBindTexture(uint32_t target, uint32_t texture)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, BindTexture) && gl->BindTexture)
        gl->BindTexture(target, texture);
}

void glFinish(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Finish) && gl->Finish)
        gl->Finish();
}

void glFlush(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Flush) && gl->Flush)
        gl->Flush();
}

void glDrawBuffer(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DrawBuffer) && gl->DrawBuffer)
        gl->DrawBuffer(mode);
}

void glReadBuffer(uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ReadBuffer) && gl->ReadBuffer)
        gl->ReadBuffer(mode);
}

void glReadPixels(int32_t x, int32_t y, int32_t width, int32_t height,
                  uint32_t format, uint32_t type, void *pixels)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ReadPixels) && gl->ReadPixels)
        gl->ReadPixels(x, y, width, height, format, type, pixels);
}

const uint8_t *glGetString(uint32_t name)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetString) && gl->GetString)
        return gl->GetString(name);
    return 0;
}

void glGetIntegerv(uint32_t pname, int32_t *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetIntegerv) && gl->GetIntegerv)
        gl->GetIntegerv(pname, params);
}

void glGetFloatv(uint32_t pname, float *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetFloatv) && gl->GetFloatv)
        gl->GetFloatv(pname, params);
}

uint32_t glGetError(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetError) && gl->GetError)
        return gl->GetError();
    return 0;
}

void glHint(uint32_t target, uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Hint) && gl->Hint)
        gl->Hint(target, mode);
}

void glPixelStorei(uint32_t pname, int32_t param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PixelStorei) && gl->PixelStorei)
        gl->PixelStorei(pname, param);
}

void gluPerspective(double fovy, double aspect, double zNear, double zFar)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Perspective) && gl->Perspective)
        gl->Perspective(fovy, aspect, zNear, zFar);
}

int32_t gluBuild2DMipmaps(uint32_t target, int32_t internalFormat,
                          int32_t width, int32_t height, uint32_t format,
                          uint32_t type, const void *data)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Build2DMipmaps) && gl->Build2DMipmaps)
        return gl->Build2DMipmaps(target, internalFormat, width, height,
                                  format, type, data);
    return 0;
}

void glVertexPointer(int32_t size, uint32_t type, int32_t stride,
                     const void *pointer)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, VertexPointer) && gl->VertexPointer)
        gl->VertexPointer(size, type, stride, pointer);
}

void glTexCoordPointer(int32_t size, uint32_t type, int32_t stride,
                       const void *pointer)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexCoordPointer) && gl->TexCoordPointer)
        gl->TexCoordPointer(size, type, stride, pointer);
}

void glColorPointer(int32_t size, uint32_t type, int32_t stride,
                    const void *pointer)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ColorPointer) && gl->ColorPointer)
        gl->ColorPointer(size, type, stride, pointer);
}

void glEnableClientState(uint32_t cap)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, EnableClientState) && gl->EnableClientState)
        gl->EnableClientState(cap);
}

void glDisableClientState(uint32_t cap)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DisableClientState) && gl->DisableClientState)
        gl->DisableClientState(cap);
}

void glClientActiveTextureARB(uint32_t texture)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ClientActiveTextureARB) &&
        gl->ClientActiveTextureARB)
        gl->ClientActiveTextureARB(texture);
}

void glDrawArrays(uint32_t mode, int32_t first, int32_t count)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DrawArrays) && gl->DrawArrays)
        gl->DrawArrays(mode, first, count);
}

void glDrawElements(uint32_t mode, int32_t count, uint32_t type,
                    const void *indices)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DrawElements) && gl->DrawElements)
        gl->DrawElements(mode, count, type, indices);
}

void glLockArrays(uint32_t first, int32_t count)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LockArrays) && gl->LockArrays)
        gl->LockArrays(first, count);
}

void glUnlockArrays(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, UnlockArrays) && gl->UnlockArrays)
        gl->UnlockArrays();
}

void glClearDepth(double depth)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ClearDepth) && gl->ClearDepth)
        gl->ClearDepth(depth);
}

void glColorMask(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ColorMask) && gl->ColorMask)
        gl->ColorMask(r, g, b, a);
}

void glPolygonOffset(float factor, float units)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PolygonOffset) && gl->PolygonOffset)
        gl->PolygonOffset(factor, units);
}

void glStencilFunc(uint32_t func, int32_t ref, uint32_t mask)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, StencilFunc) && gl->StencilFunc)
        gl->StencilFunc(func, ref, mask);
}

void glStencilOp(uint32_t fail, uint32_t zfail, uint32_t zpass)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, StencilOp) && gl->StencilOp)
        gl->StencilOp(fail, zfail, zpass);
}

void glStencilMask(uint32_t mask)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, StencilMask) && gl->StencilMask)
        gl->StencilMask(mask);
}

void glClearStencil(int32_t s)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ClearStencil) && gl->ClearStencil)
        gl->ClearStencil(s);
}

void glMultMatrixf(const float *m)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, MultMatrixf) && gl->MultMatrixf)
        gl->MultMatrixf(m);
}

void glLoadMatrixd(const double *m)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LoadMatrixd) && gl->LoadMatrixd)
        gl->LoadMatrixd(m);
}

void glMultMatrixd(const double *m)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, MultMatrixd) && gl->MultMatrixd)
        gl->MultMatrixd(m);
}

void glGetDoublev(uint32_t pname, double *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetDoublev) && gl->GetDoublev)
        gl->GetDoublev(pname, params);
}

void glGetBooleanv(uint32_t pname, uint8_t *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetBooleanv) && gl->GetBooleanv)
        gl->GetBooleanv(pname, params);
}

void glActiveTextureARB(uint32_t texture)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ActiveTextureARB) && gl->ActiveTextureARB)
        gl->ActiveTextureARB(texture);
}

void glMultiTexCoord2fARB(uint32_t target, float s, float t)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, MultiTexCoord2fARB) && gl->MultiTexCoord2fARB)
        gl->MultiTexCoord2fARB(target, s, t);
}

void glMultiTexCoord2fvARB(uint32_t target, const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, MultiTexCoord2fvARB) && gl->MultiTexCoord2fvARB)
        gl->MultiTexCoord2fvARB(target, v);
}

void glNormal3f(float nx, float ny, float nz)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Normal3f) && gl->Normal3f)
        gl->Normal3f(nx, ny, nz);
}

void glNormal3fv(const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Normal3fv) && gl->Normal3fv)
        gl->Normal3fv(v);
}

void glNormalPointer(uint32_t type, int32_t stride, const void *pointer)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, NormalPointer) && gl->NormalPointer)
        gl->NormalPointer(type, stride, pointer);
}

void glLightf(uint32_t light, uint32_t pname, float param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Lightf) && gl->Lightf)
        gl->Lightf(light, pname, param);
}

void glLightfv(uint32_t light, uint32_t pname, const float *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Lightfv) && gl->Lightfv)
        gl->Lightfv(light, pname, params);
}

void glLightModelf(uint32_t pname, float param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LightModelf) && gl->LightModelf)
        gl->LightModelf(pname, param);
}

void glLightModelfv(uint32_t pname, const float *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LightModelfv) && gl->LightModelfv)
        gl->LightModelfv(pname, params);
}

void glLightModeli(uint32_t pname, int32_t param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LightModeli) && gl->LightModeli)
        gl->LightModeli(pname, param);
}

void glMaterialf(uint32_t face, uint32_t pname, float param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Materialf) && gl->Materialf)
        gl->Materialf(face, pname, param);
}

void glMaterialfv(uint32_t face, uint32_t pname, const float *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Materialfv) && gl->Materialfv)
        gl->Materialfv(face, pname, params);
}

void glColorMaterial(uint32_t face, uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ColorMaterial) && gl->ColorMaterial)
        gl->ColorMaterial(face, mode);
}

void glFogf(uint32_t pname, float param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Fogf) && gl->Fogf)
        gl->Fogf(pname, param);
}

void glFogfv(uint32_t pname, const float *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Fogfv) && gl->Fogfv)
        gl->Fogfv(pname, params);
}

void glFogi(uint32_t pname, int32_t param)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Fogi) && gl->Fogi)
        gl->Fogi(pname, param);
}

void glLineWidth(float width)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, LineWidth) && gl->LineWidth)
        gl->LineWidth(width);
}

void glPointSize(float size)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PointSize) && gl->PointSize)
        gl->PointSize(size);
}

void glColor3ub(uint8_t r, uint8_t g, uint8_t b)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Color3ub) && gl->Color3ub)
        gl->Color3ub(r, g, b);
}

void glVertex2i(int32_t x, int32_t y)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Vertex2i) && gl->Vertex2i)
        gl->Vertex2i(x, y);
}

void glVertex2fv(const float *v)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Vertex2fv) && gl->Vertex2fv)
        gl->Vertex2fv(v);
}

void glTexCoord2i(int32_t s, int32_t t)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexCoord2i) && gl->TexCoord2i)
        gl->TexCoord2i(s, t);
}

void glRectf(float x1, float y1, float x2, float y2)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Rectf) && gl->Rectf)
        gl->Rectf(x1, y1, x2, y2);
}

void glGetTexLevelParameteriv(uint32_t target, int32_t level, uint32_t pname,
                              int32_t *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GetTexLevelParameteriv) &&
        gl->GetTexLevelParameteriv)
        gl->GetTexLevelParameteriv(target, level, pname, params);
}

uint8_t glIsTexture(uint32_t texture)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, IsTexture) && gl->IsTexture)
        return gl->IsTexture(texture);
    return 0;
}

void glCopyTexImage2D(uint32_t target, int32_t level, uint32_t internalformat,
                      int32_t x, int32_t y, int32_t width, int32_t height,
                      int32_t border)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, CopyTexImage2D) && gl->CopyTexImage2D)
        gl->CopyTexImage2D(target, level, internalformat, x, y, width, height,
                           border);
}

void glCopyTexSubImage2D(uint32_t target, int32_t level, int32_t xoffset,
                         int32_t yoffset, int32_t x, int32_t y, int32_t width,
                         int32_t height)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, CopyTexSubImage2D) && gl->CopyTexSubImage2D)
        gl->CopyTexSubImage2D(target, level, xoffset, yoffset, x, y, width,
                              height);
}

void glClipPlane(uint32_t plane, const double *equation)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ClipPlane) && gl->ClipPlane)
        gl->ClipPlane(plane, equation);
}

uint32_t glGenLists(int32_t range)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, GenLists) && gl->GenLists)
        return gl->GenLists(range);
    return 0;
}

void glNewList(uint32_t list, uint32_t mode)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, NewList) && gl->NewList)
        gl->NewList(list, mode);
}

void glEndList(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, EndList) && gl->EndList)
        gl->EndList();
}

void glCallList(uint32_t list)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, CallList) && gl->CallList)
        gl->CallList(list);
}

void glCallLists(int32_t n, uint32_t type, const void *lists)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, CallLists) && gl->CallLists)
        gl->CallLists(n, type, lists);
}

void glDeleteLists(uint32_t list, int32_t range)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DeleteLists) && gl->DeleteLists)
        gl->DeleteLists(list, range);
}

void glListBase(uint32_t base)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, ListBase) && gl->ListBase)
        gl->ListBase(base);
}

void glTexEnvfv(uint32_t target, uint32_t pname, const float *params)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, TexEnvfv) && gl->TexEnvfv)
        gl->TexEnvfv(target, pname, params);
}

void glPushAttrib(uint32_t mask)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PushAttrib) && gl->PushAttrib)
        gl->PushAttrib(mask);
}

void glPopAttrib(void)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, PopAttrib) && gl->PopAttrib)
        gl->PopAttrib();
}

void glRasterPos2i(int32_t x, int32_t y)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, RasterPos2i) && gl->RasterPos2i)
        gl->RasterPos2i(x, y);
}

void glBitmap(int32_t width, int32_t height, float xorig, float yorig,
              float xmove, float ymove, const uint8_t *bitmap)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, Bitmap) && gl->Bitmap)
        gl->Bitmap(width, height, xorig, yorig, xmove, ymove, bitmap);
}

void glDrawPixels(int32_t width, int32_t height, uint32_t format,
                  uint32_t type, const void *pixels)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, DrawPixels) && gl->DrawPixels)
        gl->DrawPixels(width, height, format, type, pixels);
}

uint8_t glIsList(uint32_t list)
{
    const aar_gl *gl = aar_gl_bound();

    if (AAR_GL_COVERS(gl, IsList) && gl->IsList)
        return gl->IsList(list);
    return 0;
}
