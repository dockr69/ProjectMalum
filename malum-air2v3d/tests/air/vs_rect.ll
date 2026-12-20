; Board fixture for the A690 draw spike: a RECTLIST corner per vertex, (vid * 32, vid * 32) in window
; coordinates (the draw disables the viewport transform), no attributes, no varyings.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"

define <4 x float> @vs_rect(i32 %vid) {
entry:
  %f = uitofp i32 %vid to float
  %p = fmul float %f, 3.200000e+01
  %x = insertelement <4 x float> <float 0.0, float 0.0, float 0.0, float 1.0>, float %p, i32 0
  %xy = insertelement <4 x float> %x, float %p, i32 1
  ret <4 x float> %xy
}

!air.vertex = !{!0}
!0 = !{ptr @vs_rect, !1, !2}
!1 = !{!3}
!3 = !{!"air.position"}
!2 = !{!4}
!4 = !{i32 0, !"air.vertex_id", !"air.arg_name", !"vid"}
