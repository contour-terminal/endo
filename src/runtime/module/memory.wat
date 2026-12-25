;; SPDX-License-Identifier: Apache-2.0
;;
;; A part of the runtime: blocks of linear memory, which all threads of a program share. What is in use is written down
;; in the memory itself, so each thread has an instance of this module, and none of them knows more than the others.
;;
;; Each block is as large as a power of two, from 32 bytes to 2 GiB, and starts with a word that holds that power. A
;; block that is given back is used again for the same size only. So taking and giving back need no search, and at
;; most half of a block is unused.
;;
;;   0          1 while a thread changes what follows, and 2 if others wait for that
;;   4          where the part starts that was never used; 0 before the first call
;;   8 + 4 * p  the first free block of the size 2^p; 0 if there is none. Its second word is the next one.
;;   256        the first block
(module
  (import "host" "memory" (memory 1 65536 shared))
  (export "memory" (memory 0))

  ;; Waits until no other thread changes what is in use.
  (func $lock
    (if (i32.atomic.rmw.cmpxchg (i32.const 0) (i32.const 0) (i32.const 1))
      (then
        (loop $again
          ;; From here on, whoever is done has to wake somebody.
          (if (i32.atomic.rmw.xchg (i32.const 0) (i32.const 2))
            (then
              (drop (memory.atomic.wait32 (i32.const 0) (i32.const 2) (i64.const -1)))
              (br $again)))))))

  ;; Between `$lock` and the exchange that ends it, nothing is called: a call can fail because the stack is full, and
  ;; then all other threads would wait forever. Nothing else in there can fail.

  ;; Takes a block with room for $size bytes, which hold anything. The result is a multiple of 8, or 0 if there is not
  ;; that much memory.
  (func (export "take") (param $size i32) (result i32)
    (local $power i32) (local $head i32) (local $block i32) (local $end i64)
    ;; With the word in front, and one to stay at a multiple of 8.
    (if (i32.gt_u (local.get $size) (i32.const 0x7FFFFFF8)) (then (return (i32.const 0))))
    (local.set $power
      (i32.sub (i32.const 32) (i32.clz (i32.add (local.get $size) (i32.const 7)))))
    (if (i32.lt_u (local.get $power) (i32.const 5)) (then (local.set $power (i32.const 5))))
    (local.set $head (i32.add (i32.const 8) (i32.shl (local.get $power) (i32.const 2))))
    (call $lock)
    (local.set $block (i32.load (local.get $head)))
    (if (local.get $block)
      (then (i32.store (local.get $head) (i32.load offset=4 (local.get $block))))
      (else
        (local.set $block (i32.load (i32.const 4)))
        (if (i32.eqz (local.get $block)) (then (local.set $block (i32.const 256))))
        (local.set $end
          (i64.add (i64.extend_i32_u (local.get $block)) (i64.shl (i64.const 1) (i64.extend_i32_u (local.get $power)))))
        ;; The last page is never used, so that every end fits into 32 bits.
        (if (i64.gt_u (local.get $end) (i64.const 0xFFFF0000))
          (then
            (if (i32.eq (i32.atomic.rmw.xchg (i32.const 0) (i32.const 0)) (i32.const 2))
              (then (drop (memory.atomic.notify (i32.const 0) (i32.const 1)))))
            (return (i32.const 0))))
        (if (i64.gt_u (local.get $end) (i64.shl (i64.extend_i32_u (memory.size)) (i64.const 16)))
          (then
            (if (i32.eq
                  (memory.grow
                    (i32.sub
                      (i32.wrap_i64 (i64.shr_u (i64.add (local.get $end) (i64.const 0xFFFF)) (i64.const 16)))
                      (memory.size)))
                  (i32.const -1))
              (then
                (if (i32.eq (i32.atomic.rmw.xchg (i32.const 0) (i32.const 0)) (i32.const 2))
                  (then (drop (memory.atomic.notify (i32.const 0) (i32.const 1)))))
                (return (i32.const 0))))))
        (i32.store (i32.const 4) (i32.wrap_i64 (local.get $end)))
        (i32.store (local.get $block) (local.get $power))))
    (if (i32.eq (i32.atomic.rmw.xchg (i32.const 0) (i32.const 0)) (i32.const 2))
      (then (drop (memory.atomic.notify (i32.const 0) (i32.const 1)))))
    (i32.add (local.get $block) (i32.const 8)))

  ;; How many bytes there is room for in a block that `take` has given.
  (func (export "room") (param $address i32) (result i32)
    (i32.sub
      (i32.shl (i32.const 1) (i32.load (i32.sub (local.get $address) (i32.const 8))))
      (i32.const 8)))

  ;; Gives a block back, which nobody uses any more.
  (func (export "give") (param $address i32)
    (local $block i32) (local $head i32)
    (local.set $block (i32.sub (local.get $address) (i32.const 8)))
    (local.set $head (i32.add (i32.const 8) (i32.shl (i32.load (local.get $block)) (i32.const 2))))
    (call $lock)
    (i32.store offset=4 (local.get $block) (i32.load (local.get $head)))
    (i32.store (local.get $head) (local.get $block))
    (if (i32.eq (i32.atomic.rmw.xchg (i32.const 0) (i32.const 0)) (i32.const 2))
      (then (drop (memory.atomic.notify (i32.const 0) (i32.const 1))))))
)
