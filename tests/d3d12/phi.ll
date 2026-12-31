; Exercise DXIL produced by front ends which keep a dead predecessor.
; The live back edge must survive. A second loop reaches the same result
; through two latches, with different values on the two incoming edges.
target triple = "dxil-ms-dx"

%dx.types.Handle = type { i8* }
%struct.RWByteAddressBuffer = type { i32 }

define void @main() {
entry:
  %output = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 1, i32 0, i32 0, i1 false)
  %id = call i32 @dx.op.threadId.i32(i32 93, i32 0)
  %offset = shl i32 %id, 2
  br label %loop

loop:
  %counter = phi i32 [ 0, %entry ], [ %next, %loop ], [ 99, %dead ]
  %next = add i32 %counter, 1
  %again = icmp ule i32 %next, %id
  br i1 %again, label %loop, label %start

dead:
  br label %loop

start:
  br label %count

count:
  %value = phi i32 [ 0, %start ], [ %by_one, %one ], [ %by_two, %two ]
  %end = icmp uge i32 %value, %next
  br i1 %end, label %done, label %step

step:
  %left = sub i32 %next, %value
  %pair = icmp uge i32 %left, 2
  br i1 %pair, label %two, label %one

one:
  %by_one = add i32 %value, 1
  br label %count

two:
  %by_two = add i32 %value, 2
  br label %count

done:
  call void @dx.op.bufferStore.i32(i32 69, %dx.types.Handle %output, i32 %offset, i32 undef,
                                   i32 %value, i32 undef, i32 undef, i32 undef, i8 1)
  ret void
}

declare i32 @dx.op.threadId.i32(i32, i32) nounwind readnone
declare %dx.types.Handle @dx.op.createHandle(i32, i8, i32, i32, i1) nounwind readonly
declare void @dx.op.bufferStore.i32(i32, %dx.types.Handle, i32, i32, i32, i32, i32, i32, i8) nounwind

!dx.version = !{!0}
!dx.valver = !{!1}
!dx.shaderModel = !{!2}
!dx.resources = !{!3}
!dx.entryPoints = !{!6}
!0 = !{i32 1, i32 0}
!1 = !{i32 1, i32 8}
!2 = !{!"cs", i32 6, i32 0}
!3 = !{null, !4, null, null}
!4 = !{!5}
!5 = !{i32 0, %struct.RWByteAddressBuffer* undef, !"output", i32 0, i32 0, i32 1,
       i32 11, i1 false, i1 false, i1 false, null}
!6 = !{void ()* @main, !"main", null, !3, !7}
!7 = !{i32 0, i64 16, i32 4, !8}
!8 = !{i32 8, i32 1, i32 1}
