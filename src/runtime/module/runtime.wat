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
;;
;; Functions that can fail a check take, after their arguments, the number of the calling module and the
;; number of the mark, or -1 for a mark that is proven: then nothing is checked.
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
  ;; The program was stopped by Ctrl-C. Generated code never throws it anew. A host function that learns from
  ;; `enter` that a program it called ended this way passes that on by throwing this tag itself.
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
  (func (export "check")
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

  ;; How many bits the type of the integer in a box has.
  (func $width_of (param $box eqref) (result i32)
    (if (i32.or
          (ref.test (ref $box_i8) (local.get $box)) (ref.test (ref $box_u8) (local.get $box)))
      (then (return (i32.const 8))))
    (if (i32.or
          (ref.test (ref $box_i16) (local.get $box)) (ref.test (ref $box_u16) (local.get $box)))
      (then (return (i32.const 16))))
    (if (i32.or
          (ref.test (ref $box_i32) (local.get $box)) (ref.test (ref $box_u32) (local.get $box)))
      (then (return (i32.const 32))))
    (i32.const 64))

  ;; A box of the same type as $like, with as many of the lowest bits of $value as fit.
  (func $box_like (param $like eqref) (param $value i64) (result eqref) (local $low i32)
    (local.set $low (i32.wrap_i64 (local.get $value)))
    (if (ref.test (ref $box_i8) (local.get $like))
      (then (return (struct.new $box_i8 (i32.extend8_s (local.get $low))))))
    (if (ref.test (ref $box_i16) (local.get $like))
      (then (return (struct.new $box_i16 (i32.extend16_s (local.get $low))))))
    (if (ref.test (ref $box_i32) (local.get $like))
      (then (return (struct.new $box_i32 (local.get $low)))))
    (if (ref.test (ref $box_u8) (local.get $like))
      (then (return (struct.new $box_u8 (i32.and (local.get $low) (i32.const 0xff))))))
    (if (ref.test (ref $box_u16) (local.get $like))
      (then (return (struct.new $box_u16 (i32.and (local.get $low) (i32.const 0xffff))))))
    (if (ref.test (ref $box_u32) (local.get $like))
      (then (return (struct.new $box_u32 (local.get $low)))))
    (if (ref.test (ref $box_i64) (local.get $like))
      (then (return (struct.new $box_i64 (local.get $value)))))
    (struct.new $box_u64 (local.get $value)))

  ;; Fails unless $amount is at least 0 and below the width of the integer in $box.
  (func $check_shift (param $box eqref) (param $amount i64) (param $module i32) (param $mark i32)
    (if (i32.eq (local.get $mark) (i32.const -1)) (then (return)))
    ;; Read as unsigned, a negative amount is too large as well.
    (if (i64.ge_u (local.get $amount) (i64.extend_i32_u (call $width_of (local.get $box))))
      (then (throw $failure (local.get $module) (local.get $mark)))))

  ;; The built-ins shiftLeft and shiftRight, which keeps the sign.
  (func (export "shift_left")
    (param $box eqref) (param $amount i64) (param $module i32) (param $mark i32) (result eqref)
    (call $check_shift (local.get $box) (local.get $amount) (local.get $module) (local.get $mark))
    (call $box_like (local.get $box) (i64.shl (call $integer_in (local.get $box)) (local.get $amount))))
  (func (export "shift_right")
    (param $box eqref) (param $amount i64) (param $module i32) (param $mark i32) (result eqref)
    (local $value i64)
    (call $check_shift (local.get $box) (local.get $amount) (local.get $module) (local.get $mark))
    (local.set $value (call $integer_in (local.get $box)))
    (call $box_like (local.get $box)
      ;; Smaller unsigned numbers are not negative as 64 bits.
      (if (result i64) (ref.test (ref $box_u64) (local.get $box))
        (then (i64.shr_u (local.get $value) (local.get $amount)))
        (else (i64.shr_s (local.get $value) (local.get $amount))))))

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

  ;; ---- For the host

  ;; Runs a program and catches every exception. The first result says how the program ended, the other two
  ;; depend on it:
  ;;
  ;;   0 Returned    0               0
  ;;   1 Failure     module number   mark number
  ;;   2 Exit        exit code       0
  ;;   3 Cancelled   0               0
  ;;   4 Foreign     0               0             an exception this module does not define
  ;;
  ;; A trap is not caught; the call of `enter` fails with it, and the host has to call `recover`.
  ;;
  ;; Requirement: a host function that enters a program passes on every ending but Returned, traps included,
  ;; to the program that called it. It must not go on as if nothing had happened: this module would still
  ;; hold state of the program that was stopped.
  (func (export "enter") (param $program (ref $program)) (result i32 i32 i32)
    (local $first i32) (local $second i32)
    ;; What an earlier program left behind. During a cleanup, the host is calling back, and the program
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
