;; SPDX-License-Identifier: Apache-2.0
;;
;; What generic code does with the values of heap.wat. Those do not say what they are, so each function here gets a
;; description of their type. No program uses it yet.
;;
;; A value whose type is not known takes 8 bytes: a signed integer with its sign in all higher bits, an unsigned one or a
;; `bool` with zeros there, the bits of a float, or a value of heap.wat.
;;
;; A description is in linear memory, for as long as the program runs. It has no users to count.
;;
;;   0          its kind:
;;                0  `unit`
;;                1  signed integers
;;                2  unsigned integers and `bool`
;;                3  f32
;;                4  f64
;;                5  texts: an object without values, the number of bytes in slot 0, and the bytes behind it
;;                6  lists: 0, or an object with the first element in slot 0 and the rest of the list in slot 1
;;                7  tuples, records and unions, `option` and `result` among them. An object, whose highest 8 bits of
;;                   the second word are the number of the case; or for a case without fields only that number
;;                8  what cannot be compared: a function value, which has the number of its code in slot 0 and then what
;;                   it keeps; a `ref` with its content in slot 0; and a `lazy`, see `force`
;;                9  bigints: as a text, whose bytes are 1 or 0 as an `i32`, for whether it is negative, and then its digits
;;                   as `$bigint` in types.wat has them
;;   4          of a list the description of its elements; of kind 7 how many cases it has
;;   8 + 4 * c  of kind 7 the address of what describes case c: the number of its fields, and then the description of
;;              each field
;;
;; Generated code keeps more in front of a description, which nothing here reads:
;;
;;   -32, -28, -24, -20  the descriptions of its parts, such as its type arguments, or 0
;;   -12        how elements of the type are in a buffer, see slot 2 in countedBuffers.wat
;;   -8         the number of the code that copies a value of the type into a collected one. It gets the description and
;;              the value, which it only looks at
;;   -4         the number of the code for the reverse
;;
;; Descriptions can go round in a circle, as those of a tree do.
(module
  ;; include: types.wat
  (import "memory" "memory" (memory 1 65536 shared))
  (import "heap" "make" (func $make (param i32) (result i32)))
  (import "heap" "make_bytes" (func $make_bytes (param i32) (result i32)))
  (import "heap" "keep" (func $keep (param i32)))
  (import "heap" "release" (func $release (param i32)))
  (import "heap" "objects" (global $objects (mut i32)))
  (import "runtime" "countdown" (global $countdown (mut i32)))
  (import "runtime" "check" (func $check))
  (import "runtime" "era" (global $era (mut i32)))
  (import "runtime" "failure" (tag $failure (param i32 i32)))

  ;; Counts for the next question for Ctrl-C, as in runtime.wat.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; How the texts $left and $right compare by their bytes: below 0, 0 or above 0.
  (func $compare_texts (export "compare_texts") (param $left i32) (param $right i32) (result i32)
    (local $rest i32) (local $a i32) (local $b i32) (local $shorter i32)
    (local.set $a (i32.load offset=8 (local.get $left)))
    (local.set $b (i32.load offset=8 (local.get $right)))
    (local.set $shorter (i32.sub (i32.gt_u (local.get $a) (local.get $b)) (i32.lt_u (local.get $a) (local.get $b))))
    (local.set $rest (select (local.get $a) (local.get $b) (i32.lt_u (local.get $a) (local.get $b))))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (local.set $a (i32.load8_u offset=16 (local.get $left)))
        (local.set $b (i32.load8_u offset=16 (local.get $right)))
        (if (i32.ne (local.get $a) (local.get $b)) (then (return (i32.sub (local.get $a) (local.get $b)))))
        (local.set $left (i32.add (local.get $left) (i32.const 1)))
        (local.set $right (i32.add (local.get $right) (i32.const 1)))
        (local.set $rest (i32.sub (local.get $rest) (i32.const 1)))
        (br $next)))
    ;; One is the start of the other: the shorter one is less.
    (local.get $shorter))

  ;; The number of elements of $list, which it takes over.
  (func (export "length") (param $list i32) (result i64)
    (local $rest i32) (local $length i64)
    (local.set $rest (local.get $list))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $rest)))
        (local.set $length (i64.add (local.get $length) (i64.const 1)))
        (local.set $rest (i32.load offset=16 (local.get $rest)))
        (br $next)))
    (call $release (local.get $list))
    (local.get $length))

  ;; The elements of $list in the opposite order. A cell that only this list has is used again.
  (func (export "turned") (param $list i32) (result i32)
    (local $behind i32) (local $rest i32) (local $cell i32) (local $info i32)
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $list)))
        (local.set $rest (i32.load offset=16 (local.get $list)))
        (local.set $cell (local.get $list))
        (if (i32.ne (i32.load (local.get $list)) (i32.const 1))
          (then
            (local.set $info (i32.load offset=4 (local.get $list)))
            (local.set $cell (call $make (local.get $info)))
            (if (i32.eqz (local.get $cell)) (then (unreachable)))
            (i64.store offset=8 (local.get $cell) (i64.load offset=8 (local.get $list)))
            (if (i32.and (local.get $info) (i32.const 0x100))
              (then (call $keep (i32.load offset=8 (local.get $list)))))
            (call $keep (local.get $rest))
            (call $release (local.get $list))))
        (i32.store offset=16 (local.get $cell) (local.get $behind))
        (local.set $behind (local.get $cell))
        (local.set $list (local.get $rest))
        (br $next)))
    (local.get $behind))

  ;; Room for $size bytes of a description, which stays as long as the program.
  (func $allocate (export "allocate") (param $size i32) (result i32)
    (local $address i32)
    (local.set $address (call $make_bytes (i32.add (local.get $size) (i32.const 8))))
    (if (i32.eqz (local.get $address)) (then (unreachable)))
    ;; It is no value that somebody could have forgotten to release.
    (global.set $objects (i32.sub (global.get $objects) (i32.const 1)))
    (i32.add (local.get $address) (i32.const 8)))

  ;; The description that `remember` has noted in the list $noted for the same parts, or 0.
  (func (export "find") (param $noted i32) (param $a i32) (param $b i32) (param $c i32) (param $d i32) (result i32)
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $noted)))
        (if
          (i32.and
            (i32.and
              (i32.eq (i32.load offset=8 (local.get $noted)) (local.get $a))
              (i32.eq (i32.load offset=12 (local.get $noted)) (local.get $b)))
            (i32.and
              (i32.eq (i32.load offset=16 (local.get $noted)) (local.get $c))
              (i32.eq (i32.load offset=20 (local.get $noted)) (local.get $d))))
          (then (return (i32.load offset=4 (local.get $noted)))))
        (local.set $noted (i32.load (local.get $noted)))
        (br $next)))
    (i32.const 0))

  ;; Notes a description with its parts. The result is the longer list.
  (func (export "remember") (param $noted i32) (param $type i32) (param $a i32) (param $b i32) (param $c i32) (param $d i32) (result i32)
    (local $entry i32)
    (local.set $entry (call $allocate (i32.const 24)))
    (i32.store (local.get $entry) (local.get $noted))
    (i32.store offset=4 (local.get $entry) (local.get $type))
    (i32.store offset=8 (local.get $entry) (local.get $a))
    (i32.store offset=12 (local.get $entry) (local.get $b))
    (i32.store offset=16 (local.get $entry) (local.get $c))
    (i32.store offset=20 (local.get $entry) (local.get $d))
    (local.get $entry))

  ;; The code of all function values. The first place is empty, so that 0 is no code.
  (table $functions (export "functions") 1 funcref)

  ;; Gives $code a place in the table. The result is its number.
  (func (export "register") (param $code funcref) (result i32)
    (local $number i32)
    (local.set $number (table.grow $functions (local.get $code) (i32.const 1)))
    (if (i32.eq (local.get $number) (i32.const -1)) (then (unreachable)))
    (local.get $number))

  ;; Computes the value of a `lazy` unless that was done before. $lazy is lent. Its slots are: while it is computed, the
  ;; number of the era; the function value that computes it, or 0 when it is done; and the value.
  ;; If that ends with an exception, the next call tries again. A body that needs the value it computes is a failed check.
  (func (export "force") (param $lazy i32)
    (local $body i32) (local $exception exnref)
    (local.set $body (i32.load offset=16 (local.get $lazy)))
    (if (i32.eqz (local.get $body)) (then (return)))
    (if (i32.eq (i32.load offset=8 (local.get $lazy)) (global.get $era))
      ;; RuntimeCheck LazyNeedsItself
      (then (throw $failure (i32.const -1) (i32.const 0))))
    (i32.store offset=8 (local.get $lazy) (global.get $era))
    (local.set $exception
      (block $failed (result exnref)
        (try_table (catch_all_ref $failed)
          ;; The call takes over one user of the function value.
          (call $keep (local.get $body))
          (i64.store offset=24 (local.get $lazy)
            (call_indirect $functions (type $code_of_lazy)
              (local.get $body)
              (i32.load offset=8 (local.get $body)))))
        (i32.store offset=16 (local.get $lazy) (i32.const 0))
        (call $release (local.get $body))
        (return)))
    (i32.store offset=8 (local.get $lazy) (i32.const 0))
    (throw_ref (local.get $exception)))
  (type $code_of_lazy (func (param i32) (result i64)))

  ;; The program keeps $value until its end, so nobody could have forgotten to release it.
  (func (export "forever") (param $value i32) (result i32)
    (global.set $objects (i32.sub (global.get $objects) (i32.const 1)))
    (local.get $value))

  ;; The host keeps $value until the program ends, and takes over one user. One that somebody else keeps as well is
  ;; counted there, or lives as long as the program already.
  (func (export "handed_over") (param $value i32)
    (if (i32.eq (i32.load (local.get $value)) (i32.const 1))
      (then (global.set $objects (i32.sub (global.get $objects) (i32.const 1))))))

  ;; Whether the texts $left and $right have the same bytes: 1 or 0.
  (func (export "equal_texts") (param $left i32) (param $right i32) (result i32)
    (if (i64.ne (i64.load offset=8 (local.get $left)) (i64.load offset=8 (local.get $right)))
      (then (return (i32.const 0))))
    (i32.eqz (call $compare_texts (local.get $left) (local.get $right))))

  ;; A text with room for $size bytes, which hold anything, and for 8 more, which `append` can write to.
  (func $new_text (export "new_text") (param $size i64) (result i32)
    (local $slots i64) (local $text i32)
    (if (i64.le_u (local.get $size) (i64.const 0x7fffff00))
      (then
        ;; Small ones come from the heap of the thread, which needs no lock.
        (local.set $slots (i64.shr_u (i64.add (local.get $size) (i64.const 23)) (i64.const 3)))
        (local.set $text
          (if (result i32) (i64.lt_u (local.get $slots) (i64.const 255))
            (then (call $make (i32.wrap_i64 (local.get $slots))))
            (else (call $make_bytes (i32.add (i32.wrap_i64 (local.get $size)) (i32.const 16))))))))
    (if (i32.eqz (local.get $text)) (then (unreachable)))
    (i64.store offset=8 (local.get $text) (local.get $size))
    (local.get $text))

  ;; Copies the bytes of $text to $to, 8 at a time, and up to 7 more. The result is the address behind them.
  (func (export "append") (param $to i32) (param $text i32) (result i32)
    (local $end i32)
    (local.set $end (i32.add (local.get $to) (i32.load offset=8 (local.get $text))))
    (block $done
      (loop $next
        (br_if $done (i32.ge_u (local.get $to) (local.get $end)))
        (i64.store align=1 (local.get $to) (i64.load offset=16 align=1 (local.get $text)))
        (local.set $to (i32.add (local.get $to) (i32.const 8)))
        (local.set $text (i32.add (local.get $text) (i32.const 8)))
        (br $next)))
    (local.get $end))

  ;; An integer in decimal digits. $value has its sign in all higher bits if $signed is 1.
  (func (export "text_of_integer") (param $value i64) (param $signed i32) (result i32)
    (local $rest i64) (local $size i64) (local $text i32) (local $at i32) (local $negative i32)
    (if (local.get $signed)
      (then
        (local.set $negative (i64.lt_s (local.get $value) (i64.const 0)))
        ;; As an unsigned number, this is right for the smallest one, too.
        (if (local.get $negative) (then (local.set $value (i64.sub (i64.const 0) (local.get $value)))))))
    (local.set $size (i64.extend_i32_u (local.get $negative)))
    (local.set $rest (local.get $value))
    (loop $next
      (local.set $size (i64.add (local.get $size) (i64.const 1)))
      (local.set $rest (i64.div_u (local.get $rest) (i64.const 10)))
      (br_if $next (i64.ne (local.get $rest) (i64.const 0))))
    (local.set $text (call $new_text (local.get $size)))
    (local.set $at (i32.add (local.get $text) (i32.wrap_i64 (local.get $size))))
    (loop $next
      (local.set $rest (i64.div_u (local.get $value) (i64.const 10)))
      (i32.store8 offset=15 (local.get $at)
        (i32.add
          (i32.const 48)
          (i32.wrap_i64 (i64.sub (local.get $value) (i64.mul (local.get $rest) (i64.const 10))))))
      (local.set $at (i32.sub (local.get $at) (i32.const 1)))
      (local.set $value (local.get $rest))
      (br_if $next (i64.ne (local.get $value) (i64.const 0))))
    (if (local.get $negative) (then (i32.store8 offset=16 (local.get $text) (i32.const 45))))
    (local.get $text))

  ;; A counted text with the bytes of a collected one.
  (func (export "from_string") (param $string (ref $string)) (result i32)
    (local $text i32) (local $index i32) (local $size i32)
    (local.set $size (array.len (local.get $string)))
    (local.set $text (call $new_text (i64.extend_i32_u (local.get $size))))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (i32.store8 offset=16 (i32.add (local.get $text) (local.get $index))
          (array.get_u $string (local.get $string) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $text))

  ;; A collected text with the bytes of a counted one, which it takes over.
  (func (export "to_string") (param $text i32) (result (ref $string))
    (local $string (ref $string)) (local $index i32) (local $size i32)
    (local.set $size (i32.load offset=8 (local.get $text)))
    (local.set $string (array.new_default $string (local.get $size)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $size)))
        (array.set $string (local.get $string) (local.get $index)
          (i32.load8_u offset=16 (i32.add (local.get $text) (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $release (local.get $text))
    (local.get $string))

  ;; The number of the case of a value of kind 7.
  (func $case_of (param $value i32) (result i32)
    (if (result i32) (i32.lt_u (local.get $value) (i32.const 256))
      (then (local.get $value))
      (else (i32.shr_u (i32.load offset=4 (local.get $value)) (i32.const 24)))))

  ;; Whether two values of a type are equal: 1 or 0. Both are lent. The program ends if there is no memory left.
  ;;
  ;; It does not call itself, since a value can be deep and the stack is not. What is still to be compared stands in
  ;; objects: a description, a value of each side, and the next such object, which alone counts as a value.
  (func (export "equal") (param $type i32) (param $left i64) (param $right i64) (result i32)
    (local $kind i32) (local $later i32) (local $new i32) (local $a i32) (local $b i32) (local $fields i32) (local $index i32)
    (block $different
      (loop $next
        (block $same
          (local.set $kind (i32.load (local.get $type)))
          (br_if $same (i32.eqz (local.get $kind)))
          (if (i32.lt_u (local.get $kind) (i32.const 3))
            (then
              (br_if $different (i64.ne (local.get $left) (local.get $right)))
              (br $same)))
          (if (i32.eq (local.get $kind) (i32.const 3))
            (then
              (br_if $different
                (f32.ne
                  (f32.reinterpret_i32 (i32.wrap_i64 (local.get $left)))
                  (f32.reinterpret_i32 (i32.wrap_i64 (local.get $right)))))
              (br $same)))
          (if (i32.eq (local.get $kind) (i32.const 4))
            (then
              (br_if $different (f64.ne (f64.reinterpret_i64 (local.get $left)) (f64.reinterpret_i64 (local.get $right))))
              (br $same)))
          (local.set $a (i32.wrap_i64 (local.get $left)))
          (local.set $b (i32.wrap_i64 (local.get $right)))
          ;; Two bigints are equal if their bytes are.
          (if (i32.or (i32.eq (local.get $kind) (i32.const 5)) (i32.eq (local.get $kind) (i32.const 9)))
            (then
              (br_if $different (call $compare_texts (local.get $a) (local.get $b)))
              (br $same)))
          (call $count)
          (if (i32.eq (local.get $kind) (i32.const 6))
            (then
              (if (i32.or (i32.eqz (local.get $a)) (i32.eqz (local.get $b)))
                (then
                  (br_if $different (i32.or (local.get $a) (local.get $b)))
                  (br $same)))
              ;; The rest of the list, unless there is none.
              (if (i32.or (i32.load offset=16 (local.get $a)) (i32.load offset=16 (local.get $b)))
                (then
                  (local.set $new (call $make (i32.const 0x804)))
                  (if (i32.eqz (local.get $new)) (then (unreachable)))
                  (i32.store offset=8 (local.get $new) (local.get $type))
                  (i64.store offset=16 (local.get $new) (i64.load32_u offset=16 (local.get $a)))
                  (i64.store offset=24 (local.get $new) (i64.load32_u offset=16 (local.get $b)))
                  (i32.store offset=32 (local.get $new) (local.get $later))
                  (local.set $later (local.get $new))))
              (local.set $type (i32.load offset=4 (local.get $type)))
              (local.set $left (i64.load offset=8 (local.get $a)))
              (local.set $right (i64.load offset=8 (local.get $b)))
              (br $next)))
          (local.set $index (call $case_of (local.get $a)))
          (br_if $different (i32.ne (local.get $index) (call $case_of (local.get $b))))
          (br_if $same (i32.lt_u (local.get $a) (i32.const 256)))
          (local.set $fields (i32.load offset=8 (i32.add (local.get $type) (i32.shl (local.get $index) (i32.const 2)))))
          (local.set $index (i32.load (local.get $fields)))
          (br_if $same (i32.eqz (local.get $index)))
          ;; The last fields wait, and the first one is next.
          (loop $field
            (local.set $index (i32.sub (local.get $index) (i32.const 1)))
            (local.set $type
              (i32.load offset=4 (i32.add (local.get $fields) (i32.shl (local.get $index) (i32.const 2)))))
            (local.set $left (i64.load offset=8 (i32.add (local.get $a) (i32.shl (local.get $index) (i32.const 3)))))
            (local.set $right (i64.load offset=8 (i32.add (local.get $b) (i32.shl (local.get $index) (i32.const 3)))))
            (if (local.get $index)
              (then
                (local.set $new (call $make (i32.const 0x804)))
                (if (i32.eqz (local.get $new)) (then (unreachable)))
                (i32.store offset=8 (local.get $new) (local.get $type))
                (i64.store offset=16 (local.get $new) (local.get $left))
                (i64.store offset=24 (local.get $new) (local.get $right))
                (i32.store offset=32 (local.get $new) (local.get $later))
                (local.set $later (local.get $new))
                (br $field))))
          (br $next))
        (if (i32.eqz (local.get $later)) (then (return (i32.const 1))))
        ;; The first of what waits. Its next one is taken out before it is released.
        (local.set $new (local.get $later))
        (local.set $type (i32.load offset=8 (local.get $new)))
        (local.set $left (i64.load offset=16 (local.get $new)))
        (local.set $right (i64.load offset=24 (local.get $new)))
        (local.set $later (i32.load offset=32 (local.get $new)))
        (i32.store offset=32 (local.get $new) (i32.const 0))
        (call $release (local.get $new))
        (br $next)))
    (call $release (local.get $later))
    (i32.const 0))

  ;; How two values of a type with an order compare: 1 less, 2 equal, 4 greater, 0 none of them, as with nan. Both are
  ;; lent. The type is of the kinds 1 to 5, or one of the records Size, TimeSpan and DateTime.
  (func (export "order") (param $type i32) (param $left i64) (param $right i64) (result i32)
    (local $kind i32) (local $a f64) (local $b f64)
    (local.set $kind (i32.load (local.get $type)))
    ;; The only objects with an order are a Size, a TimeSpan and a DateTime. They go by their last field, an `i64`.
    (if (i32.eq (local.get $kind) (i32.const 7))
      (then
        (local.set $kind (i32.const 1))
        (local.set $left (call $last_slot (i32.wrap_i64 (local.get $left))))
        (local.set $right (call $last_slot (i32.wrap_i64 (local.get $right))))))
    (if (i32.eq (local.get $kind) (i32.const 9))
      (then
        (local.set $kind (i32.const 1))
        (local.set $left
          (i64.extend_i32_s (call $compare_bigints (i32.wrap_i64 (local.get $left)) (i32.wrap_i64 (local.get $right)))))
        (local.set $right (i64.const 0))))
    (if (i32.eq (local.get $kind) (i32.const 5))
      (then
        (local.set $left
          (i64.extend_i32_s (call $compare_texts (i32.wrap_i64 (local.get $left)) (i32.wrap_i64 (local.get $right)))))
        (local.set $right (i64.const 0))))
    ;; With the highest bit turned, unsigned numbers are in the order of signed ones.
    (if (i32.eq (local.get $kind) (i32.const 2))
      (then
        (local.set $left (i64.xor (local.get $left) (i64.const 0x8000000000000000)))
        (local.set $right (i64.xor (local.get $right) (i64.const 0x8000000000000000)))))
    (if (i32.eq (i32.shr_u (i32.add (local.get $kind) (i32.const 1)) (i32.const 1)) (i32.const 2))
      (then
        (if (i32.eq (local.get $kind) (i32.const 3))
          (then
            (local.set $a (f64.promote_f32 (f32.reinterpret_i32 (i32.wrap_i64 (local.get $left)))))
            (local.set $b (f64.promote_f32 (f32.reinterpret_i32 (i32.wrap_i64 (local.get $right))))))
          (else
            (local.set $a (f64.reinterpret_i64 (local.get $left)))
            (local.set $b (f64.reinterpret_i64 (local.get $right)))))
        (return
          (i32.or
            (f64.lt (local.get $a) (local.get $b))
            (i32.or
              (i32.shl (f64.eq (local.get $a) (local.get $b)) (i32.const 1))
              (i32.shl (f64.gt (local.get $a) (local.get $b)) (i32.const 2)))))))
    (if (i32.or (i32.eqz (local.get $kind)) (i32.gt_u (local.get $kind) (i32.const 5))) (then (unreachable)))
    (i32.or
      (i64.lt_s (local.get $left) (local.get $right))
      (i32.or
        (i32.shl (i64.eq (local.get $left) (local.get $right)) (i32.const 1))
        (i32.shl (i64.gt_s (local.get $left) (local.get $right)) (i32.const 2)))))

  ;; How two bigints compare: below 0, 0 or above 0.
  (func $compare_bigints (param $left i32) (param $right i32) (result i32)
    (local $sign i32) (local $at i32) (local $a i32) (local $b i32)
    (local.set $a (i32.load offset=16 (local.get $left)))
    (local.set $b (i32.load offset=16 (local.get $right)))
    (if (i32.ne (local.get $a) (local.get $b)) (then (return (i32.sub (local.get $b) (local.get $a)))))
    (local.set $sign (select (i32.const -1) (i32.const 1) (local.get $a)))
    (local.set $at (i32.load offset=8 (local.get $left)))
    (local.set $b (i32.load offset=8 (local.get $right)))
    (if (i32.ne (local.get $at) (local.get $b))
      (then (return (select (local.get $sign) (i32.sub (i32.const 0) (local.get $sign)) (i32.gt_u (local.get $at) (local.get $b))))))
    ;; From the highest digit down to the first one, which is behind the sign.
    (block $end
      (loop $next
        (local.set $at (i32.sub (local.get $at) (i32.const 4)))
        (br_if $end (i32.eqz (local.get $at)))
        (local.set $a (i32.load offset=16 (i32.add (local.get $left) (local.get $at))))
        (local.set $b (i32.load offset=16 (i32.add (local.get $right) (local.get $at))))
        (br_if $next (i32.eq (local.get $a) (local.get $b)))
        (return
          (select (local.get $sign) (i32.sub (i32.const 0) (local.get $sign)) (i32.gt_u (local.get $a) (local.get $b))))))
    (i32.const 0))

  ;; A counted copy of a collected bigint.
  (func (export "from_bigint") (param $bigint (ref $bigint)) (result i32)
    (local $copy i32) (local $index i32) (local $count i32) (local $digits (ref $magnitude))
    (local.set $digits (struct.get $bigint $digits (local.get $bigint)))
    (local.set $count (array.len (local.get $digits)))
    (local.set $copy (call $new_text (i64.shl (i64.extend_i32_u (i32.add (local.get $count) (i32.const 1))) (i64.const 2))))
    (i32.store offset=16 (local.get $copy) (struct.get $bigint $negative (local.get $bigint)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $count)))
        (i32.store offset=20 (i32.add (local.get $copy) (i32.shl (local.get $index) (i32.const 2)))
          (array.get $magnitude (local.get $digits) (local.get $index)))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (local.get $copy))

  ;; A collected copy of a counted bigint, which it takes over.
  (func (export "to_bigint") (param $value i32) (result (ref $bigint))
    (local $digits (ref $magnitude)) (local $index i32) (local $count i32) (local $negative i32)
    (local.set $negative (i32.load offset=16 (local.get $value)))
    (local.set $count (i32.sub (i32.shr_u (i32.load offset=8 (local.get $value)) (i32.const 2)) (i32.const 1)))
    (local.set $digits (array.new_default $magnitude (local.get $count)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $count)))
        (array.set $magnitude (local.get $digits) (local.get $index)
          (i32.load offset=20 (i32.add (local.get $value) (i32.shl (local.get $index) (i32.const 2)))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $release (local.get $value))
    (struct.new $bigint (local.get $negative) (local.get $digits)))

  ;; The last slot of $object.
  (func $last_slot (param $object i32) (result i64)
    (i64.load
      (i32.add
        (local.get $object)
        (i32.shl (i32.and (i32.load offset=4 (local.get $object)) (i32.const 0xff)) (i32.const 3)))))
)
