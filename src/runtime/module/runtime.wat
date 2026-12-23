;; SPDX-License-Identifier: Apache-2.0
;;
;; The runtime module: what every program compiled from Endo shares. endo-assemble-wat turns it into bytes
;; when endo is built; ../RuntimeModule.hpp gives them to C++, with enumerations for the numbers used here.
;;
;; ---- For generated code
;;
;; Asking for Ctrl-C. Three things decrease `countdown` and call `check` when it reaches zero: every loop
;; iteration, the entry of every recursive function, and every call of a function value.
;; A loop may keep the countdown in a local. It then writes it back before each call, each `throw` and each
;; way out of the loop, and loads it again after each call, also in a handler inside the loop that catches
;; a callee's exception. Every function exported here may change the countdown, so this holds for them too.
;;
;; Cleanup. Code that has to run however a body ends, except by a trap, also when compiled inline:
;;
;;   The body ended normally:      `begin_cleanup`, the cleanup, `end_cleanup`, `cleaned`.
;;     If the cleanup throws:      `end_cleanup`, and the exception goes on.
;;   An exception left the body:   `begin_unwinding_cleanup`, the cleanup, `end_cleanup`, and the body's
;;                                 exception is thrown on.
;;     If the cleanup throws:      its exception is printed and dropped; then the same.
;;
;; An error value the cleanup returns is printed and dropped in every case.
;;
;; Values. The types below say how a value looks where its type is not known: as an `eqref`. Numbers and `bool`
;; are then in a box, and each type has a box of its own, so that a value tells its type. Small integers are
;; kept as i32, extended by their sign or by zeros, in boxes as well as outside.
;; Generated code relies on that, but where a mark is wrongly said to be proven, a value can be outside its
;; type: 100 + 100 as i8 is then 200. Proofs are trusted, so nothing corrects it.
;;
;; A list is a chain of cells, and the empty one is null, which never means that something is missing. Whoever
;; makes a cell may set its tail until others can see it; after that it does not change.
;;
;; A tuple, an option, a result, a record and a case of a union is an `$object`: a struct with a descriptor and
;; then the fields in the order of declaration. A field whose declared type is a number type of a fixed size is
;; as it is outside of boxes; every other one is an `eqref`, also where a type variable stands for a number. So
;; the layout does not depend on type arguments. Structs of one layout are one type: what an object is, only
;; its descriptor says, and of that only the content. There can be several of one type, so do not compare their
;; identity.
;;
;; A `ref` is a `$ref` with its content as an `eqref`.
;;
;; Functions. A function value is a `$function`: the number of its parameters, as many as its definition has, and
;; its generic entry. What it captured follows in fields that only the entry knows. The generic entry takes the
;; function value itself and then every argument as an `eqref`, also the value (), and returns an `eqref`. Up to
;; 8 arguments stand on their own, and `$code_1` to `$code_8` are the types of such entries. If there are more,
;; the entry is a `$code_many` and takes all of them in an array, which belongs to it.
;; Whoever calls a function value compares the number of arguments first. If it is another than that of the
;; parameters, it calls `apply_1` to `apply_8` or `apply_many`, which take the same as an entry.
;;
;; Rule: whatever generated code catches, it throws on. Only `enter` ends an exception, and a cleanup's own one
;; is dropped only where another is under way, as above. This module relies on it: after an exception it
;; expects the program to end.
(module
  ;; What `enter` runs: a program takes nothing and returns nothing.
  (type $program (func))

  ;; Text in UTF-8. In a group of its own, so that the host can make the same type.
  (type $string (array (mut i8)))

  ;; The boxes. Types of one shape are different only within one group, so they are all in this one.
  (rec
    ;; A box of a signed integer of at most 32 bits.
    (type $box_signed (sub (struct (field i32))))
    (type $box_i8 (sub final $box_signed (struct (field i32))))
    (type $box_i16 (sub final $box_signed (struct (field i32))))
    (type $box_i32 (sub final $box_signed (struct (field i32))))
    ;; A box of an unsigned integer of at most 32 bits.
    (type $box_unsigned (sub (struct (field i32))))
    (type $box_u8 (sub final $box_unsigned (struct (field i32))))
    (type $box_u16 (sub final $box_unsigned (struct (field i32))))
    (type $box_u32 (sub final $box_unsigned (struct (field i32))))
    (type $box_i64 (struct (field i64)))
    (type $box_u64 (struct (field i64)))
    (type $box_f32 (struct (field f32)))
    (type $box_f64 (struct (field f64)))
    ;; 0 or 1
    (type $box_bool (struct (field i32)))
    ;; The value ()
    (type $unit (struct)))

  ;; A list that is not empty.
  (type $cell (struct
    (field $head eqref)
    (field $tail (mut (ref null $cell)))))

  (type $strings (array (ref $string)))
  (type $values (array eqref))
  (rec
    ;; What an object is.
    (type $descriptor (struct
      (field $kind i32) ;; ObjectKind
      (field $type_name (ref $string)) ;; without its module; empty for a tuple
      (field $case_name (ref $string)) ;; empty if there are no cases
      (field $case_number i32) ;; in the order of declaration, from 0; `Some` and `Ok` are 0
      (field $field_names (ref $strings)) ;; an empty one for a field without a name
      (field $unpack (ref $unpack))))
    ;; What all objects start with.
    (type $object (sub (struct (field $descriptor (ref $descriptor)))))
    ;; Gives the fields of an object with this descriptor, numbers in their boxes.
    (type $unpack (func (param (ref $object)) (result (ref $values)))))

  ;; A mutable reference.
  (type $ref (struct (field $content (mut eqref))))

  ;; A function value.
  (type $function (sub (struct
    (field $arity i32)
    (field $code (ref func)))))
  ;; Its generic entry, by the number of arguments.
  (type $code_1 (func (param (ref $function) eqref) (result eqref)))
  (type $code_2 (func (param (ref $function) eqref eqref) (result eqref)))
  (type $code_3 (func (param (ref $function) eqref eqref eqref) (result eqref)))
  (type $code_4 (func (param (ref $function) eqref eqref eqref eqref) (result eqref)))
  (type $code_5 (func (param (ref $function) eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_6 (func (param (ref $function) eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_7 (func (param (ref $function) eqref eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_8 (func (param (ref $function) eqref eqref eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $arguments (array (mut eqref)))
  (type $code_many (func (param (ref $function) (ref $arguments)) (result eqref)))
  ;; A function that already has its first arguments.
  (type $partial (sub final $function (struct
    (field $arity i32)
    (field $code (ref func))
    (field $target (ref $function))
    (field $given (ref $arguments)))))

  ;; Asks the host whether Ctrl-C was pressed. Parameter: InterruptPhase; result: InterruptAnswer.
  (import "host" "poll" (func $poll (param $phase i32) (result i32)))

  ;; Writes text, an array of i8, to a Stream.
  (import "host" "write" (func $write (param $stream i32) (param $text (ref array))))
  ;; Write the digits of a float into the start of a $string of at least 32 bytes; result: how many bytes.
  (import "host" "format_f32" (func $format_f32 (param f32 (ref array)) (result i32)))
  (import "host" "format_f64" (func $format_f64 (param f64 (ref array)) (result i32)))

  ;; A failed check: the number of the module it is in, and the number of its mark there.
  (tag $failure (export "failure") (param i32 i32))
  ;; The program ends itself: its exit code.
  (tag $exit (export "exit") (param i32))
  ;; The program was stopped by Ctrl-C. Generated code never throws it anew. A host function that calls back
  ;; does so with callBack() in ../HostFunctions.hpp, which lets this exception pass.
  (tag $cancelled (export "cancelled"))

  ;; How far `countdown` counts from one question for Ctrl-C to the next. It counts everything named above, not
  ;; only loop iterations.
  (global $interval i32 (i32.const 1024))
  ;; What is left of it until the next question.
  (global $countdown (export "countdown") (mut i32) (i32.const 1024))
  ;; How many cleanups are running, one within the other.
  (global $cleaning (mut i32) (i32.const 0))
  ;; 1 if Ctrl-C was pressed during cleanup, so that the program stops after it.
  (global $stop_later (mut i32) (i32.const 0))
  ;; 1 while a cleanup is running, and after it for as long as an exception is under way: a press is then no
  ;; longer one that came before all cleanup. 0 while the program runs normally.
  (global $cleanup_started (mut i32) (i32.const 0))

  ;; Asks the host in the phase $phase and does what it answers. Throws `cancelled` only while Running.
  (func $ask (param $phase i32) (local $answer i32)
    (global.set $countdown (global.get $interval))
    (local.set $answer (call $poll (local.get $phase)))
    ;; GoOn
    (if (i32.eqz (local.get $answer)) (then (return)))
    ;; Cancel, while Running
    (if (i32.and (i32.eq (local.get $answer) (i32.const 1)) (i32.eq (local.get $phase) (i32.const 0)))
      (then (throw $cancelled)))
    ;; StopAfterCleanup, during Cleanup
    (if (i32.and (i32.eq (local.get $answer) (i32.const 3)) (i32.eq (local.get $phase) (i32.const 2)))
      (then
        (global.set $stop_later (i32.const 1))
        (return)))
    ;; Abandon, or an answer the phase does not allow
    (unreachable))

  ;; Asks for Ctrl-C. Called when the countdown has reached zero, which it sets back.
  (func $check (export "check")
    ;; Cleanup or Running
    (call $ask (select (i32.const 2) (i32.const 0) (global.get $cleaning))))

  ;; Starts the cleanup of a body that ended normally.
  (func $begin_cleanup (export "begin_cleanup")
    (global.set $cleanup_started (i32.const 1))
    (global.set $cleaning (i32.add (global.get $cleaning) (i32.const 1))))

  ;; Starts the cleanup of a body that an exception left. Asks for Ctrl-C at once: if this is the first
  ;; cleanup since the program ran normally, a press seen now is older than the cleanup and must not count
  ;; as one made during it. Later cleanups ask as well, but there a press does count.
  (func (export "begin_unwinding_cleanup") (local $phase i32)
    ;; Cleanup or UnwindingStart
    (local.set $phase (select (i32.const 2) (i32.const 1) (global.get $cleanup_started)))
    (call $begin_cleanup)
    (call $ask (local.get $phase)))

  ;; Ends a cleanup, however it ended.
  (func (export "end_cleanup")
    (global.set $cleaning (i32.sub (global.get $cleaning) (i32.const 1))))

  ;; Called after the cleanup of a body that ended normally: throws `cancelled` if Ctrl-C was pressed
  ;; meanwhile, once no cleanup is running any more.
  (func (export "cleaned")
    (if (global.get $cleaning) (then (return)))
    (if (global.get $stop_later)
      (then
        (global.set $stop_later (i32.const 0))
        ;; $cleanup_started stays 1: the user was told that cleanup is running, so a press from now on is
        ;; meant for cleanup.
        (throw $cancelled)))
    (global.set $cleanup_started (i32.const 0)))

  ;; ---- Whole numbers

  ;; The upper half of the product of two unsigned numbers, from the products of their halves.
  (func $mul_high_u64 (param $a i64) (param $b i64) (result i64)
    (local $a_high i64) (local $b_high i64) (local $middle i64) (local $other i64)
    (local.set $a_high (i64.shr_u (local.get $a) (i64.const 32)))
    (local.set $b_high (i64.shr_u (local.get $b) (i64.const 32)))
    (local.set $a (i64.and (local.get $a) (i64.const 0xffffffff)))
    (local.set $b (i64.and (local.get $b) (i64.const 0xffffffff)))
    ;; Neither sum can overflow: (2^32 - 1)^2 + 2 * (2^32 - 1) = 2^64 - 1.
    (local.set $middle
      (i64.add
        (i64.mul (local.get $a_high) (local.get $b))
        (i64.shr_u (i64.mul (local.get $a) (local.get $b)) (i64.const 32))))
    (local.set $other
      (i64.add
        (i64.mul (local.get $a) (local.get $b_high))
        (i64.and (local.get $middle) (i64.const 0xffffffff))))
    (i64.add
      (i64.mul (local.get $a_high) (local.get $b_high))
      (i64.add
        (i64.shr_u (local.get $middle) (i64.const 32))
        (i64.shr_u (local.get $other) (i64.const 32)))))

  ;; The upper half of the product of two signed numbers.
  (func $mul_high_i64 (param $a i64) (param $b i64) (result i64)
    ;; Read as unsigned, a negative number is 2^64 too large, which adds the other one to the upper half.
    (i64.sub
      (i64.sub
        (call $mul_high_u64 (local.get $a) (local.get $b))
        (i64.and (i64.shr_s (local.get $a) (i64.const 63)) (local.get $b)))
      (i64.and (i64.shr_s (local.get $b) (i64.const 63)) (local.get $a))))

  ;; Whether the product of two numbers does not fit: 1 or 0.
  (func $mul_overflows_i64 (export "mul_overflows_i64") (param $a i64) (param $b i64) (result i32)
    ;; It fits if the upper half only repeats the sign of the lower one.
    (i64.ne
      (call $mul_high_i64 (local.get $a) (local.get $b))
      (i64.shr_s (i64.mul (local.get $a) (local.get $b)) (i64.const 63))))
  (func $mul_overflows_u64 (export "mul_overflows_u64") (param $a i64) (param $b i64) (result i32)
    (i64.ne (call $mul_high_u64 (local.get $a) (local.get $b)) (i64.const 0)))

  (func $mul_overflows (param $a i64) (param $b i64) (param $signed i32) (result i32)
    (if (result i32) (local.get $signed)
      (then (call $mul_overflows_i64 (local.get $a) (local.get $b)))
      (else (call $mul_overflows_u64 (local.get $a) (local.get $b)))))

  ;; $base to the power of $exponent, which is not negative. Both are signed if $signed is 1. The second result
  ;; is 1 if the power does not fit.
  (func $power (param $base i64) (param $exponent i64) (param $signed i32) (result i64 i32)
    (local $power i64) (local $overflows i32)
    (local.set $power (i64.const 1))
    (loop $next
      (if (i64.ne (i64.and (local.get $exponent) (i64.const 1)) (i64.const 0))
        (then
          (local.set $overflows
            (i32.or (local.get $overflows)
              (call $mul_overflows (local.get $power) (local.get $base) (local.get $signed))))
          (local.set $power (i64.mul (local.get $power) (local.get $base)))))
      (local.set $exponent (i64.shr_u (local.get $exponent) (i64.const 1)))
      ;; Squared only if the square is a factor of the result, so that one that does not fit counts.
      (if (i64.ne (local.get $exponent) (i64.const 0))
        (then
          (local.set $overflows
            (i32.or (local.get $overflows)
              (call $mul_overflows (local.get $base) (local.get $base) (local.get $signed))))
          (local.set $base (i64.mul (local.get $base) (local.get $base)))
          (br $next))))
    (local.get $power) (local.get $overflows))
  (func (export "pow_i64") (param $base i64) (param $exponent i64) (result i64 i32)
    (call $power (local.get $base) (local.get $exponent) (i32.const 1)))
  (func (export "pow_u64") (param $base i64) (param $exponent i64) (result i64 i32)
    (call $power (local.get $base) (local.get $exponent) (i32.const 0)))

  ;; The integer in a box, extended to 64 bits as its type says.
  (func $integer_in (param $box eqref) (result i64)
    (if (ref.test (ref $box_signed) (local.get $box))
      (then (return (i64.extend_i32_s
        (struct.get $box_signed 0 (ref.cast (ref $box_signed) (local.get $box)))))))
    (if (ref.test (ref $box_unsigned) (local.get $box))
      (then (return (i64.extend_i32_u
        (struct.get $box_unsigned 0 (ref.cast (ref $box_unsigned) (local.get $box)))))))
    (if (ref.test (ref $box_i64) (local.get $box))
      (then (return (struct.get $box_i64 0 (ref.cast (ref $box_i64) (local.get $box))))))
    (struct.get $box_u64 0 (ref.cast (ref $box_u64) (local.get $box))))

  ;; ---- Text

  ;; The value ().
  (global (export "unit") (ref $unit) (struct.new $unit))

  (data $words "truefalse()")

  ;; The digits of the unsigned number $value, after a `-` if $negative is 1.
  (func $digits (param $value i64) (param $negative i32) (result (ref $string))
    (local $rest i64) (local $length i32) (local $text (ref $string))
    (local.set $length (local.get $negative))
    (local.set $rest (local.get $value))
    (loop $count
      (local.set $length (i32.add (local.get $length) (i32.const 1)))
      (local.set $rest (i64.div_u (local.get $rest) (i64.const 10)))
      (br_if $count (i64.ne (local.get $rest) (i64.const 0))))
    ;; Filled with `-`, of which the digits leave the first if there is to be one.
    (local.set $text (array.new $string (i32.const 45) (local.get $length)))
    (loop $write
      (local.set $length (i32.sub (local.get $length) (i32.const 1)))
      (array.set $string (local.get $text) (local.get $length)
        (i32.add (i32.const 48) (i32.wrap_i64 (i64.rem_u (local.get $value) (i64.const 10)))))
      (local.set $value (i64.div_u (local.get $value) (i64.const 10)))
      (br_if $write (i64.ne (local.get $value) (i64.const 0))))
    (local.get $text))

  ;; The digits of the signed number $value.
  (func $signed_digits (param $value i64) (result (ref $string))
    (if (result (ref $string)) (i64.lt_s (local.get $value) (i64.const 0))
      ;; The smallest number stays as it is, which is right as an unsigned one.
      (then (call $digits (i64.sub (i64.const 0) (local.get $value)) (i32.const 1)))
      (else (call $digits (local.get $value) (i32.const 0)))))

  ;; $text with room for $more bytes after its first $length.
  (func $resized (param $text (ref $string)) (param $length i32) (param $more i32) (result (ref $string))
    (local $copy (ref $string))
    (local.set $copy (array.new_default $string (i32.add (local.get $length) (local.get $more))))
    (array.copy $string $string
      (local.get $copy) (i32.const 0) (local.get $text) (i32.const 0) (local.get $length))
    (local.get $copy))

  ;; A string of $length zeros, to be filled at once. More bytes than an array can have are out of memory.
  (func (export "new_string") (param $length i64) (result (ref $string))
    (array.new_default $string
      (select
        (i32.wrap_i64 (local.get $length))
        (i32.const -1)
        (i64.le_u (local.get $length) (i64.const 0xffffffff)))))

  ;; How $left and $right compare by their bytes: below 0, 0 or above 0 if $left is less, equal or greater.
  (func (export "compare_strings") (param $left (ref $string)) (param $right (ref $string)) (result i32)
    (local $index i32) (local $common i32) (local $difference i32)
    (local.set $common
      (select
        (array.len (local.get $left))
        (array.len (local.get $right))
        (i32.lt_u (array.len (local.get $left)) (array.len (local.get $right)))))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $common)))
        (local.set $difference
          (i32.sub
            (array.get_u $string (local.get $left) (local.get $index))
            (array.get_u $string (local.get $right) (local.get $index))))
        (if (local.get $difference) (then (return (local.get $difference))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    ;; One is the start of the other: the shorter one is less.
    (i32.sub
      (i32.gt_u (array.len (local.get $left)) (local.get $common))
      (i32.gt_u (array.len (local.get $right)) (local.get $common))))

  ;; Whether $left and $right have the same bytes: 1 or 0.
  (func (export "equal_strings") (param $left (ref $string)) (param $right (ref $string)) (result i32)
    (local $index i32)
    (if (ref.eq (local.get $left) (local.get $right)) (then (return (i32.const 1))))
    (local.set $index (array.len (local.get $left)))
    (if (i32.ne (local.get $index) (array.len (local.get $right))) (then (return (i32.const 0))))
    (loop $next
      (if (i32.eqz (local.get $index)) (then (return (i32.const 1))))
      (local.set $index (i32.sub (local.get $index) (i32.const 1)))
      (br_if $next
        (i32.eq
          (array.get_u $string (local.get $left) (local.get $index))
          (array.get_u $string (local.get $right) (local.get $index)))))
    (i32.const 0))

  ;; The built-in codepoint_length: how many Unicode code points $text has.
  (func (export "codepoint_length") (param $text (ref $string)) (result i64)
    (local $index i32) (local $count i32)
    (local.set $index (array.len (local.get $text)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $index)))
        (local.set $index (i32.sub (local.get $index) (i32.const 1)))
        ;; Every byte but those of the form 10xxxxxx starts one.
        (local.set $count
          (i32.add (local.get $count)
            (i32.ne
              (i32.and (array.get_u $string (local.get $text) (local.get $index)) (i32.const 0xc0))
              (i32.const 0x80))))
        (br $next)))
    (i64.extend_i32_u (local.get $count)))

  ;; The built-in toText: any value as text, a string as it is.
  (func $to_text (export "to_text") (param $value eqref) (result (ref $string))
    (local $buffer (ref $string))
    (if (ref.test (ref $string) (local.get $value))
      (then (return (ref.cast (ref $string) (local.get $value)))))
    (if (i32.or (ref.test (ref $box_signed) (local.get $value)) (ref.test (ref $box_i64) (local.get $value)))
      (then (return (call $signed_digits (call $integer_in (local.get $value))))))
    (if (i32.or
          (ref.test (ref $box_unsigned) (local.get $value)) (ref.test (ref $box_u64) (local.get $value)))
      (then (return (call $digits (call $integer_in (local.get $value)) (i32.const 0)))))
    (if (ref.test (ref $box_bool) (local.get $value))
      (then
        (return
          (if (result (ref $string)) (struct.get $box_bool 0 (ref.cast (ref $box_bool) (local.get $value)))
            (then (array.new_data $string $words (i32.const 0) (i32.const 4)))
            (else (array.new_data $string $words (i32.const 4) (i32.const 5)))))))
    (if (ref.test (ref $unit) (local.get $value))
      (then (return (array.new_data $string $words (i32.const 9) (i32.const 2)))))
    (local.set $buffer (array.new_default $string (i32.const 32)))
    (call $resized
      (local.get $buffer)
      (if (result i32) (ref.test (ref $box_f32) (local.get $value))
        (then
          (call $format_f32
            (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $value))) (local.get $buffer)))
        (else
          (call $format_f64
            (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $value))) (local.get $buffer))))
      (i32.const 0)))

  ;; The built-in println: writes any value as text, and a line end, to standard output, in one go.
  (func (export "println") (param $value eqref)
    (local $text (ref $string)) (local $length i32)
    (local.set $text (call $to_text (local.get $value)))
    (local.set $length (array.len (local.get $text)))
    (local.set $text (call $resized (local.get $text) (local.get $length) (i32.const 1)))
    (array.set $string (local.get $text) (local.get $length) (i32.const 10))
    (call $write (i32.const 0) (local.get $text)))

  ;; ---- Lists

  ;; The built-in length: how many elements $list has.
  (func (export "length") (param $list (ref null $cell)) (result i64)
    (local $length i64) (local $rest i32)
    (local.set $rest (global.get $countdown))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (local.set $rest (i32.sub (local.get $rest) (i32.const 1)))
        (if (i32.eqz (local.get $rest))
          (then
            (call $check)
            (local.set $rest (global.get $countdown))))
        (local.set $length (i64.add (local.get $length) (i64.const 1)))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (global.set $countdown (local.get $rest))
    (local.get $length))

  ;; The cell of the element $index of $list, counted from 0; null if there is none.
  (func (export "cell_at") (param $list (ref null $cell)) (param $index i64) (result (ref null $cell))
    (local $rest i32)
    (if (i64.lt_s (local.get $index) (i64.const 0)) (then (return (ref.null $cell))))
    (local.set $rest (global.get $countdown))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (br_if $end (i64.eqz (local.get $index)))
        (local.set $rest (i32.sub (local.get $rest) (i32.const 1)))
        (if (i32.eqz (local.get $rest))
          (then
            (call $check)
            (local.set $rest (global.get $countdown))))
        (local.set $index (i64.sub (local.get $index) (i64.const 1)))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (global.set $countdown (local.get $rest))
    (local.get $list))

  ;; The built-in append: a list with the elements of $left and then those of $right, which it shares.
  (func (export "append") (param $left (ref null $cell)) (param $right (ref null $cell))
    (result (ref null $cell))
    (local $before (ref $cell)) (local $last (ref $cell)) (local $new (ref $cell)) (local $rest i32)
    ;; A cell in front of the result, so that the first one is no special case.
    (local.set $before (struct.new $cell (ref.null eq) (ref.null $cell)))
    (local.set $last (local.get $before))
    (local.set $rest (global.get $countdown))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $left)))
        (local.set $rest (i32.sub (local.get $rest) (i32.const 1)))
        (if (i32.eqz (local.get $rest))
          (then
            (call $check)
            (local.set $rest (global.get $countdown))))
        (local.set $new (struct.new $cell (struct.get $cell $head (local.get $left)) (ref.null $cell)))
        (struct.set $cell $tail (local.get $last) (local.get $new))
        (local.set $last (local.get $new))
        (local.set $left (struct.get $cell $tail (local.get $left)))
        (br $next)))
    (global.set $countdown (local.get $rest))
    (struct.set $cell $tail (local.get $last) (local.get $right))
    (struct.get $cell $tail (local.get $before)))

  ;; ---- Functions

  ;; Counts for the next question for Ctrl-C.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

  ;; $count elements of $arguments from $start on.
  (func $slice (param $arguments (ref $arguments)) (param $start i32) (param $count i32)
    (result (ref $arguments))
    (local $copy (ref $arguments))
    (local.set $copy (array.new_default $arguments (local.get $count)))
    (array.copy $arguments $arguments
      (local.get $copy) (i32.const 0) (local.get $arguments) (local.get $start) (local.get $count))
    (local.get $copy))

  ;; Calls $callee with $arguments, which are as many as it has parameters.
  (func $enter_function (param $callee (ref $function)) (param $arguments (ref $arguments)) (result eqref)
    (local $code (ref func))
    (local.set $code (struct.get $function $code (local.get $callee)))
    (block $many
      (block $8 (block $7 (block $6 (block $5 (block $4 (block $3 (block $2 (block $1
        (br_table $many $1 $2 $3 $4 $5 $6 $7 $8 $many (struct.get $function $arity (local.get $callee))))
      ;; 1
      (return_call_ref $code_1
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (ref.cast (ref $code_1) (local.get $code))))
      ;; 2
      (return_call_ref $code_2
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (ref.cast (ref $code_2) (local.get $code))))
      ;; 3
      (return_call_ref $code_3
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (array.get $arguments (local.get $arguments) (i32.const 2))
        (ref.cast (ref $code_3) (local.get $code))))
      ;; 4
      (return_call_ref $code_4
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (array.get $arguments (local.get $arguments) (i32.const 2))
        (array.get $arguments (local.get $arguments) (i32.const 3))
        (ref.cast (ref $code_4) (local.get $code))))
      ;; 5
      (return_call_ref $code_5
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (array.get $arguments (local.get $arguments) (i32.const 2))
        (array.get $arguments (local.get $arguments) (i32.const 3))
        (array.get $arguments (local.get $arguments) (i32.const 4))
        (ref.cast (ref $code_5) (local.get $code))))
      ;; 6
      (return_call_ref $code_6
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (array.get $arguments (local.get $arguments) (i32.const 2))
        (array.get $arguments (local.get $arguments) (i32.const 3))
        (array.get $arguments (local.get $arguments) (i32.const 4))
        (array.get $arguments (local.get $arguments) (i32.const 5))
        (ref.cast (ref $code_6) (local.get $code))))
      ;; 7
      (return_call_ref $code_7
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (array.get $arguments (local.get $arguments) (i32.const 2))
        (array.get $arguments (local.get $arguments) (i32.const 3))
        (array.get $arguments (local.get $arguments) (i32.const 4))
        (array.get $arguments (local.get $arguments) (i32.const 5))
        (array.get $arguments (local.get $arguments) (i32.const 6))
        (ref.cast (ref $code_7) (local.get $code))))
      ;; 8
      (return_call_ref $code_8
        (local.get $callee)
        (array.get $arguments (local.get $arguments) (i32.const 0))
        (array.get $arguments (local.get $arguments) (i32.const 1))
        (array.get $arguments (local.get $arguments) (i32.const 2))
        (array.get $arguments (local.get $arguments) (i32.const 3))
        (array.get $arguments (local.get $arguments) (i32.const 4))
        (array.get $arguments (local.get $arguments) (i32.const 5))
        (array.get $arguments (local.get $arguments) (i32.const 6))
        (array.get $arguments (local.get $arguments) (i32.const 7))
        (ref.cast (ref $code_8) (local.get $code))))
    (return_call_ref $code_many
      (local.get $callee) (local.get $arguments) (ref.cast (ref $code_many) (local.get $code))))

  ;; Calls $callee with $arguments, however many it has parameters: with too few the result is a function that
  ;; takes the rest, and with too many the result is called with the remaining ones.
  (func $apply_many (export "apply_many") (type $code_many)
    (param $callee (ref $function)) (param $arguments (ref $arguments)) (result eqref)
    (local $arity i32) (local $given i32)
    (loop $next
      (call $count)
      (local.set $arity (struct.get $function $arity (local.get $callee)))
      (local.set $given (array.len (local.get $arguments)))
      (if (i32.eq (local.get $given) (local.get $arity))
        (then (return_call $enter_function (local.get $callee) (local.get $arguments))))
      (if (i32.lt_u (local.get $given) (local.get $arity))
        (then (return (call $partial (local.get $callee) (local.get $arguments)))))
      (local.set $callee
        (ref.cast (ref $function)
          (call $enter_function
            (local.get $callee)
            (call $slice (local.get $arguments) (i32.const 0) (local.get $arity)))))
      (local.set $arguments
        (call $slice
          (local.get $arguments)
          (local.get $arity)
          (i32.sub (local.get $given) (local.get $arity))))
      (br $next))
    (unreachable))
  ;; The same for arguments that are not in an array.
  (func $apply_1 (export "apply_1") (type $code_1)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 1 (local.get 1))))
  (func $apply_2 (export "apply_2") (type $code_2)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 2 (local.get 1) (local.get 2))))
  (func $apply_3 (export "apply_3") (type $code_3)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 3
      (local.get 1) (local.get 2) (local.get 3))))
  (func $apply_4 (export "apply_4") (type $code_4)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 4
      (local.get 1) (local.get 2) (local.get 3) (local.get 4))))
  (func $apply_5 (export "apply_5") (type $code_5)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 5
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5))))
  (func $apply_6 (export "apply_6") (type $code_6)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 6
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6))))
  (func $apply_7 (export "apply_7") (type $code_7)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 7
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6) (local.get 7))))
  (func $apply_8 (export "apply_8") (type $code_8)
    (return_call $apply_many (local.get 0) (array.new_fixed $arguments 8
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6) (local.get 7) (local.get 8))))

  ;; The function that takes the rest of the parameters of $target. $given are fewer than it has.
  (func $partial (export "partial") (param $target (ref $function)) (param $given (ref $arguments))
    (result (ref $function))
    (local $arity i32)
    (local.set $arity
      (i32.sub (struct.get $function $arity (local.get $target)) (array.len (local.get $given))))
    (struct.new $partial
      (local.get $arity)
      (ref.as_non_null
        (table.get $resume
          (select (local.get $arity) (i32.const 0) (i32.le_u (local.get $arity) (i32.const 8)))))
      (local.get $target)
      (local.get $given)))

  ;; The generic entries of a `$partial`, by the number of parameters; 0 stands for more than 8.
  (table $resume funcref
    (elem $resume_many $resume_1 $resume_2 $resume_3 $resume_4 $resume_5 $resume_6 $resume_7 $resume_8))
  (func $resume_many (type $code_many)
    (param $self (ref $function)) (param $rest (ref $arguments)) (result eqref)
    (local $given (ref $arguments)) (local $count i32) (local $all (ref $arguments))
    (call $count)
    (local.set $given (struct.get $partial $given (ref.cast (ref $partial) (local.get $self))))
    (local.set $count (array.len (local.get $given)))
    (local.set $all
      (array.new_default $arguments (i32.add (local.get $count) (array.len (local.get $rest)))))
    (array.copy $arguments $arguments
      (local.get $all) (i32.const 0) (local.get $given) (i32.const 0) (local.get $count))
    (array.copy $arguments $arguments
      (local.get $all) (local.get $count) (local.get $rest) (i32.const 0) (array.len (local.get $rest)))
    (return_call $enter_function
      (struct.get $partial $target (ref.cast (ref $partial) (local.get $self))) (local.get $all)))
  (func $resume_1 (type $code_1)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 1 (local.get 1))))
  (func $resume_2 (type $code_2)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 2 (local.get 1) (local.get 2))))
  (func $resume_3 (type $code_3)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 3
      (local.get 1) (local.get 2) (local.get 3))))
  (func $resume_4 (type $code_4)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 4
      (local.get 1) (local.get 2) (local.get 3) (local.get 4))))
  (func $resume_5 (type $code_5)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 5
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5))))
  (func $resume_6 (type $code_6)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 6
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6))))
  (func $resume_7 (type $code_7)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 7
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6) (local.get 7))))
  (func $resume_8 (type $code_8)
    (return_call $resume_many (local.get 0) (array.new_fixed $arguments 8
      (local.get 1) (local.get 2) (local.get 3) (local.get 4)
      (local.get 5) (local.get 6) (local.get 7) (local.get 8))))

  ;; ---- For the host

  ;; Runs a program and catches every exception. Only for the outermost call: a host function that calls back
  ;; into a program uses callBack() in ../HostFunctions.hpp, which catches nothing.
  ;;
  ;; The first result says how the program ended, the other two depend on it:
  ;;
  ;;   0 Returned    0               0
  ;;   1 Failure     module number   mark number
  ;;   2 Exit        exit code       0
  ;;   3 Cancelled   0               0
  ;;   4 Foreign     0               0             an exception this module does not define
  ;;
  ;; A trap is not caught; the call of `enter` fails with it, and the host has to call `recover`.
  ;;
  ;; Requirement: a host function that calls back passes on the error it gets from callBack(), whatever else
  ;; it does. It must not go on as if nothing had happened: this module would still hold state of the program
  ;; that was stopped.
  (func (export "enter") (param $program (ref $program)) (result i32 i32 i32)
    (local $first i32) (local $second i32)
    ;; What an earlier program left behind. During a cleanup this is not the outermost call, and the program
    ;; that is cleaning up still needs both.
    (if (i32.eqz (global.get $cleaning))
      (then
        (global.set $stop_later (i32.const 0))
        (global.set $cleanup_started (i32.const 0))))
    (block $on_foreign
      (block $on_cancelled
        (block $on_exit (result i32)
          (block $on_failure (result i32 i32)
            (try_table
              (catch $failure $on_failure) (catch $exit $on_exit) (catch $cancelled $on_cancelled)
              (catch_all $on_foreign)
              (call_ref $program (local.get $program)))
            (return (i32.const 0) (i32.const 0) (i32.const 0)))
          (local.set $second)
          (local.set $first)
          (return (i32.const 1) (local.get $first) (local.get $second)))
        (local.set $first)
        (return (i32.const 2) (local.get $first) (i32.const 0)))
      (return (i32.const 3) (i32.const 0) (i32.const 0)))
    (i32.const 4) (i32.const 0) (i32.const 0))

  ;; Makes this module's state right again after a trap, which skips the code that does so otherwise. To be
  ;; called once no program is running any more.
  (func (export "recover")
    (global.set $countdown (global.get $interval))
    (global.set $cleaning (i32.const 0))
    (global.set $stop_later (i32.const 0))
    (global.set $cleanup_started (i32.const 0)))
)
