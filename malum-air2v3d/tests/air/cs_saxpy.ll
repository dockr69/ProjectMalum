; Golden fixture for tests/test_air2ir3.py (cs_saxpy); copied from malum-air2v3d/tests/test_air2v3d.cpp.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"
declare float @air.fast_fma.f32(float, float, float)

define void @cs_saxpy(<3 x i32> %gid, ptr addrspace(1) %x_buf, ptr addrspace(1) %y_buf, ptr addrspace(2) %alpha_ubo) {
entry:
  %idx = extractelement <3 x i32> %gid, i32 0
  %px = getelementptr float, ptr addrspace(1) %x_buf, i32 %idx
  %py = getelementptr float, ptr addrspace(1) %y_buf, i32 %idx
  %x = load float, ptr addrspace(1) %px, align 4
  %y = load float, ptr addrspace(1) %py, align 4
  %a = load float, ptr addrspace(2) %alpha_ubo, align 4
  %res = call float @air.fast_fma.f32(float %a, float %x, float %y)
  store float %res, ptr addrspace(1) %py, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @cs_saxpy, !1, !2}
!1 = !{}
!2 = !{!3, !4, !5, !6}
!3 = !{i32 0, !"air.thread_position_in_grid", !"air.arg_name", !"gid"}
!4 = !{i32 1, !"air.buffer", i32 0, !"air.arg_name", !"x"}
!5 = !{i32 2, !"air.buffer", i32 1, !"air.arg_name", !"y"}
!6 = !{i32 3, !"air.buffer", i32 2, !"air.arg_name", !"alpha"}
