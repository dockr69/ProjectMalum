; Golden fixture for tests/test_air2ir3.py (fs_const): a constant colour, no resources.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"

define <4 x float> @fs_const() {
entry:
  ret <4 x float> <float 0.25, float 0.5, float 0.75, float 1.0>
}

!air.fragment = !{!0}
!0 = !{ptr @fs_const, !1, !2}
!1 = !{!3}
!3 = !{!"air.render_target", i32 0}
!2 = !{}
