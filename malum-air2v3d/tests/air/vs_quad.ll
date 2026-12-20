; Golden fixture for tests/test_air2ir3.py (vs_quad); copied from malum-air2v3d/tests/test_air2v3d.cpp.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"
%VSOut = type { <4 x float>, <2 x float> }

define %VSOut @vs_quad(<4 x float> %pos, <2 x float> %uv, ptr addrspace(2) %ubo) {
entry:
  %scale = load <4 x float>, ptr addrspace(2) %ubo, align 16
  %clip = fmul <4 x float> %pos, %scale
  %r0 = insertvalue %VSOut undef, <4 x float> %clip, 0
  %r1 = insertvalue %VSOut %r0, <2 x float> %uv, 1
  ret %VSOut %r1
}

!air.vertex = !{!0}
!0 = !{ptr @vs_quad, !1, !2}
!1 = !{!3, !4}
!3 = !{!"air.position"}
!4 = !{!"air.vertex_output", !"air.location_index", i32 0, !"air.arg_name", !"uv"}
!2 = !{!5, !6, !7}
!5 = !{i32 0, !"air.vertex_input", !"air.location_index", i32 0, !"air.arg_name", !"pos"}
!6 = !{i32 1, !"air.vertex_input", !"air.location_index", i32 1, !"air.arg_name", !"uv"}
!7 = !{i32 2, !"air.buffer", i32 0, !"air.arg_name", !"uniforms"}
