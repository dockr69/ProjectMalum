; Golden fixture for tests/test_air2ir3.py (fs_composite); copied from malum-air2v3d/tests/test_air2v3d.cpp.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"
%tex2d = type opaque
%smp = type opaque

declare <4 x float> @air.sample_texture_2d.v4f32(ptr addrspace(1), ptr addrspace(2), <2 x float>)
declare <4 x float> @air.fast_fma.v4f32(<4 x float>, <4 x float>, <4 x float>)

define <4 x float> @fs_composite(<2 x float> %uv, ptr addrspace(1) %tex, ptr addrspace(2) %smp, ptr addrspace(2) %ubo) {
entry:
  %sample = call <4 x float> @air.sample_texture_2d.v4f32(ptr addrspace(1) %tex, ptr addrspace(2) %smp, <2 x float> %uv)
  %tint = load <4 x float>, ptr addrspace(2) %ubo, align 16
  %bias = getelementptr <4 x float>, ptr addrspace(2) %ubo, i32 1
  %offset = load <4 x float>, ptr addrspace(2) %bias, align 16
  %out = call <4 x float> @air.fast_fma.v4f32(<4 x float> %sample, <4 x float> %tint, <4 x float> %offset)
  ret <4 x float> %out
}

!air.fragment = !{!0}
!0 = !{ptr @fs_composite, !1, !2}
!1 = !{!3}
!3 = !{!"air.render_target", i32 0}
!2 = !{!4, !5, !6, !7}
!4 = !{i32 0, !"air.fragment_input", !"air.location_index", i32 0, !"air.arg_name", !"uv"}
!5 = !{i32 1, !"air.texture", i32 0, !"air.arg_name", !"surface"}
!6 = !{i32 2, !"air.sampler", i32 0, !"air.arg_name", !"linearSampler"}
!7 = !{i32 3, !"air.buffer", i32 0, !"air.arg_name", !"layerParams"}
