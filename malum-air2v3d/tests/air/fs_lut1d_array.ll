; Golden fixture for tests/test_air2ir3.py (fs_lut1d_array): a per-channel 1D LUT in layers 0..2 of a 1D array
; texture, in the shape SkyLight's UberCompositeFragment uses with enable_cc (AIR 2.9 sample signature).
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"

@__air_sampler_state = internal addrspace(2) constant [2 x i64] [i64 0, i64 0], align 8

declare { <4 x float>, i8 } @air.sample_texture_1d_array.v4f32(ptr addrspace(1), ptr addrspace(2), float, i32, i1, i32, i1, float, float, i32)

define <4 x float> @fs_lut1d_array(<2 x float> %uv, ptr addrspace(1) %lut) {
entry:
  %u = extractelement <2 x float> %uv, i32 0
  %v = extractelement <2 x float> %uv, i32 1
  %r = call { <4 x float>, i8 } @air.sample_texture_1d_array.v4f32(ptr addrspace(1) %lut, ptr addrspace(2) @__air_sampler_state, float %u, i32 0, i1 false, i32 0, i1 false, float 0.0, float 0.0, i32 0)
  %g = call { <4 x float>, i8 } @air.sample_texture_1d_array.v4f32(ptr addrspace(1) %lut, ptr addrspace(2) @__air_sampler_state, float %v, i32 2, i1 false, i32 0, i1 false, float 0.0, float 0.0, i32 0)
  %rc = extractvalue { <4 x float>, i8 } %r, 0
  %gc = extractvalue { <4 x float>, i8 } %g, 0
  %out = fadd <4 x float> %rc, %gc
  ret <4 x float> %out
}

!air.fragment = !{!0}
!0 = !{ptr @fs_lut1d_array, !1, !2}
!1 = !{!3}
!3 = !{!"air.render_target", i32 0}
!2 = !{!4, !5}
!4 = !{i32 0, !"air.fragment_input", !"air.location_index", i32 0, !"air.arg_name", !"uv"}
!5 = !{i32 1, !"air.texture", i32 0, !"air.arg_name", !"lut"}
