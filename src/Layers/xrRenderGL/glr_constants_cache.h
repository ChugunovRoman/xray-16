#pragma once

#include "Layers/xrRenderGL/glSvpWorkerObjects.hpp" // R16 stage 2d: the worker's own copies of the pass programs

namespace xray::render::RENDER_NAMESPACE
{
class ECORE_API R_constants
{
private:
    // fp, non-array versions
    ICF void set(R_constant* C, R_constant_load& L, const Fmatrix& A)
    {
        VERIFY(RC_float == C->type);
        Fvector4 it[4];
        switch (L.cls)
        {
        case RC_2x4:
            it[0].set(A._11, A._21, A._31, A._41);
            it[1].set(A._12, A._22, A._32, A._42);
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniformMatrix4x2fv(program, L.location, 1, GL_TRUE, (float*)&it));
            }
            else
                CHK_GL(glUniformMatrix4x2fv(L.location, 1, GL_TRUE, (float*)&it));
            break;

        case RC_3x4:
            it[0].set(A._11, A._21, A._31, A._41);
            it[1].set(A._12, A._22, A._32, A._42);
            it[2].set(A._13, A._23, A._33, A._43);
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniformMatrix4x3fv(program, L.location, 1, GL_TRUE, (float*)&it));
            }
            else
                CHK_GL(glUniformMatrix4x3fv(L.location, 1, GL_TRUE, (float*)&it));
            break;

        case RC_4x4:
            it[0].set(A._11, A._21, A._31, A._41);
            it[1].set(A._12, A._22, A._32, A._42);
            it[2].set(A._13, A._23, A._33, A._43);
            it[3].set(A._14, A._24, A._34, A._44);
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniformMatrix4fv(program, L.location, 1, GL_TRUE, (float*)&it));
            }
            else
                CHK_GL(glUniformMatrix4fv(L.location, 1, GL_TRUE, (float*)&it));
            break;

        default:
#ifdef DEBUG
			xrDebug::Fatal(DEBUG_INFO, "Invalid constant run-time-type for '%s'", C->name.c_str());
#else
            NODEFAULT;
#endif
        }
    }

    ICF void set(R_constant* C, R_constant_load& L, const Fvector4& A)
    {
        VERIFY(RC_float == C->type);
        switch (L.cls)
        {
        case RC_1x2:
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniform2fv(program, L.location, 1, (float*)&A));
            }
            else
                CHK_GL(glUniform2fv(L.location, 1, (float*)&A));
            break;

        case RC_1x3:
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniform3fv(program, L.location, 1, (float*)&A));
            }
            else
                CHK_GL(glUniform3fv(L.location, 1, (float*)&A));
            break;

        case RC_1x4:
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniform4fv(program, L.location, 1, (float*)&A));
            }
            else
                CHK_GL(glUniform4fv(L.location, 1, (float*)&A));
            break;

        default:
#ifdef DEBUG
			xrDebug::Fatal(DEBUG_INFO, "Invalid constant run-time-type for '%s'", C->name.c_str());
#else
            NODEFAULT;
#endif
        }
    }

    ICF void set(R_constant* C, R_constant_load& L, float x, float y, float z, float w)
    {
        VERIFY(RC_float == C->type);
        switch (L.cls)
        {
        case RC_1x2:
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniform2f(program, L.location, x, y));
            }
            else
                CHK_GL(glUniform2f(L.location, x, y));
            break;

        case RC_1x3:
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniform3f(program, L.location, x, y, z));
            }
            else
                CHK_GL(glUniform3f(L.location, x, y, z));
            break;

        case RC_1x4:
            if (GLAD_GL_ARB_separate_shader_objects)
            {
                if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                    CHK_GL(glProgramUniform4f(program, L.location, x, y, z, w));
            }
            else
                CHK_GL(glUniform4f(L.location, x, y, z, w));
            break;

        default:
#ifdef DEBUG
			xrDebug::Fatal(DEBUG_INFO, "Invalid constant run-time-type for '%s'", C->name.c_str());
#else
            NODEFAULT;
#endif
        }
    }

    // scalars, non-array versions
    ICF void set(R_constant* C, R_constant_load& L, float A)
    {
        VERIFY(RC_float == C->type);
        VERIFY(RC_1x1 == L.cls);
        if (GLAD_GL_ARB_separate_shader_objects)
        {
            if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                CHK_GL(glProgramUniform1f(program, L.location, A));
        }
        else
            CHK_GL(glUniform1f(L.location, A));
    }

    ICF void set(R_constant* C, R_constant_load& L, int A)
    {
        VERIFY(RC_int == C->type);
        VERIFY(RC_1x1 == L.cls);
        if (GLAD_GL_ARB_separate_shader_objects)
        {
            if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                CHK_GL(glProgramUniform1i(program, L.location, A));
        }
        else
            CHK_GL(glUniform1i(L.location, A));
    }

public:
    // fp, non-array versions
    ICF void set(R_constant* C, const Fmatrix& A)
    {
        if (C->destination & RC_dest_pixel) { set(C, C->ps, A); }
        if (C->destination & RC_dest_vertex) { set(C, C->vs, A); }
        if (C->destination & RC_dest_geometry) { set(C, C->gs, A); }
        if (C->destination & RC_dest_all) { set(C, C->pp, A); }
    }

    ICF void set(R_constant* C, const Fvector4& A)
    {
        if (C->destination & RC_dest_pixel) { set(C, C->ps, A); }
        if (C->destination & RC_dest_vertex) { set(C, C->vs, A); }
        if (C->destination & RC_dest_geometry) { set(C, C->gs, A); }
        if (C->destination & RC_dest_all) { set(C, C->pp, A); }
    }

    ICF void set(R_constant* C, float x, float y, float z, float w)
    {
        if (C->destination & RC_dest_pixel) { set(C, C->ps, x, y, z, w); }
        if (C->destination & RC_dest_vertex) { set(C, C->vs, x, y, z, w); }
        if (C->destination & RC_dest_geometry) { set(C, C->gs, x, y, z, w); }
        if (C->destination & RC_dest_all) { set(C, C->pp, x, y, z, w); }
    }

    // scalars, non-array versions
    ICF void set(R_constant* C, float A)
    {
        if (C->destination & RC_dest_pixel) { set(C, C->ps, A); }
        if (C->destination & RC_dest_vertex) { set(C, C->vs, A); }
        if (C->destination & RC_dest_geometry) { set(C, C->gs, A); }
        if (C->destination & RC_dest_all) { set(C, C->pp, A); }
    }

    ICF void set(R_constant* C, int A)
    {
        if (C->destination & RC_dest_pixel) { set(C, C->ps, A); }
        if (C->destination & RC_dest_vertex) { set(C, C->vs, A); }
        if (C->destination & RC_dest_geometry) { set(C, C->gs, A); }
        if (C->destination & RC_dest_all) { set(C, C->pp, A); }
    }

    // fp, array versions
    ICF void seta(R_constant* C, u32 e, const Fmatrix& A)
    {
        R_constant_load L;
        if (C->destination & RC_dest_pixel) { L = C->ps; }
        if (C->destination & RC_dest_vertex) { L = C->vs; }
        if (C->destination & RC_dest_geometry) { L = C->gs; }
        if (C->destination & RC_dest_all) { L = C->pp; }
        L.location += e;
        set(C, L, A);
    }

    ICF void seta(R_constant* C, u32 e, const Fvector4& A)
    {
        R_constant_load L;
        if (C->destination & RC_dest_pixel) { L = C->ps; }
        if (C->destination & RC_dest_vertex) { L = C->vs; }
        if (C->destination & RC_dest_geometry) { L = C->gs; }
        if (C->destination & RC_dest_all) { L = C->pp; }
        L.location += e;
        set(C, L, A);
    }

    ICF void seta(R_constant* C, u32 e, float x, float y, float z, float w)
    {
        R_constant_load L;
        if (C->destination & RC_dest_pixel) { L = C->ps; }
        if (C->destination & RC_dest_vertex) { L = C->vs; }
        if (C->destination & RC_dest_geometry) { L = C->gs; }
        if (C->destination & RC_dest_all) { L = C->pp; }
        L.location += e;
        set(C, L, x, y, z, w);
    }

    // `count` consecutive float4 elements of an array constant from element `e` in one call (CBackend::set_ca_rows,
    // plans/render_instancing/plan.md) - same result as `count` seta(C, e + i, rows[i]) calls.
    ICF void seta_rows(R_constant* C, u32 e, const Fvector4* rows, u32 count)
    {
        VERIFY(RC_float == C->type);
        R_constant_load L;
        if (C->destination & RC_dest_pixel) { L = C->ps; }
        if (C->destination & RC_dest_vertex) { L = C->vs; }
        if (C->destination & RC_dest_geometry) { L = C->gs; }
        if (C->destination & RC_dest_all) { L = C->pp; }
        VERIFY(RC_1x4 == L.cls);
        if (GLAD_GL_ARB_separate_shader_objects)
        {
            if (const GLuint program = SvpWorkerObjectsProgram(L.program))
                CHK_GL(glProgramUniform4fv(program, L.location + e, count, (const float*)rows));
        }
        else
            CHK_GL(glUniform4fv(L.location + e, count, (const float*)rows));
    }

    // TODO: OGL: Implement constant caching through UBOs
    ICF void flush() { }
};
} // namespace xray::render::RENDER_NAMESPACE
