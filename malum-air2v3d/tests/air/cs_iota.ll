; Board fixture for the A690 compute spike: out[gid] = gid * 3 + 7, one UAV, no constants buffer.
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32"

define void @cs_iota(<3 x i32> %gid, ptr addrspace(1) %out_buf) {
entry:
  %idx = extractelement <3 x i32> %gid, i32 0
  %m = mul i32 %idx, 3
  %v = add i32 %m, 7
  %p = getelementptr i32, ptr addrspace(1) %out_buf, i32 %idx
  store i32 %v, ptr addrspace(1) %p, align 4
  ret void
}

!air.kernel = !{!0}
!0 = !{ptr @cs_iota, !1, !2}
!1 = !{}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.thread_position_in_grid", !"air.arg_name", !"gid"}
!4 = !{i32 1, !"air.buffer", i32 0, !"air.arg_name", !"out"}
