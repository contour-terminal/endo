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
;;   An `exitWith` leaves `main`:  `leaving_main` with its value, or `leaving_main_from` for an `Error` with
;;                                 the built-in record; then for each cleanup the same as if the body
;;                                 had ended normally, and last `leave_main`, or `leave_loaded` in a
;;                                 module or session, whose shell goes on.
;;     If the cleanup throws:      an `exit` is dropped, see `is_exit`. Any other exception goes on.
;;   An exception left the body:   `begin_unwinding_cleanup`, the cleanup, `end_cleanup`, and the body's
;;                                 exception is thrown on.
;;     If the cleanup throws:      its exception is dropped, and printed if it is a `failure`; then the same.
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
;; makes a cell may set its tail until others can see it; nothing else may ever write it.
;;
;; A tuple, an option, a result, a record and a case of a union is an `$object`: a struct with a descriptor and
;; then the fields in the order of declaration. A field whose declared type is a number type of a fixed size is
;; as it is outside of boxes; every other one is an `eqref`, also where a type variable stands for a number. So
;; the layout does not depend on type arguments. Structs of one layout are one type: what an object is, only
;; its descriptor says, and of that only the content. There can be several of one type, so do not compare their
;; identity.
;;
;; An opaque value, such as an open file, is a `$object_number`: an object with the number by which the host
;; knows it.
;;
;; A `ref` is a `$ref` with its content as an `eqref`. A `lazy` is a `$lazy`, which `force` reads.
;;
;; Sequences. A `seq` is a `$seq`, and `start` begins a traversal: it gives a `$frame`, which belongs to whoever
;; asked for it. The frame holds everything that the body needs to go on where it was. To get an element, call
;; its function `$next` with the frame itself. The result is the frame that now holds the element, to be used
;; instead of the old one from then on, or null after the last element; then the traversal is over, and nobody
;; may call again. It is another frame if the body ends with all elements of a second sequence: the first frame
;; is not needed any more then, so a chain of sequences needs neither stack nor memory. A traversal that is
;; left early is simply dropped. An element can be null, the empty list.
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

  ;; An unlimited integer: 1 if it is negative, and its magnitude in base 2^32, the least significant digit first
  ;; and without leading zeros. Zero has no digits and is not negative.
  (type $magnitude (array (mut i32)))
  (type $bigint (struct
    (field $negative i32)
    (field $digits (ref $magnitude))))

  ;; A list that is not empty.
  (type $cell (struct
    (field $head eqref)
    (field $tail (mut (ref null $cell)))))

  ;; Written only while the host describes a type; see `define_descriptor`.
  (type $strings (array (mut (ref $string))))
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

  ;; The structs of the objects that the host makes, by what their fields hold: the same types as generated code
  ;; has for them. ObjectLayout in ../Values.hpp numbers them in this order.
  (type $object_empty (sub final $object (struct (field (ref $descriptor)))))
  (type $object_value (sub final $object (struct (field (ref $descriptor)) (field eqref))))
  (type $object_number (sub final $object (struct (field (ref $descriptor)) (field i64))))
  (type $object_error (sub final $object (struct (field (ref $descriptor)) (field i64) (field eqref))))
  (type $object_3_values (sub final $object (struct
    (field (ref $descriptor)) (field eqref) (field eqref) (field eqref))))
  (type $object_date_time (sub final $object (struct
    (field (ref $descriptor))
    (field i64) (field i64) (field i64) (field i64) (field i64) (field i64) (field i64))))
  (type $object_8_values (sub final $object (struct
    (field (ref $descriptor))
    (field eqref) (field eqref) (field eqref) (field eqref)
    (field eqref) (field eqref) (field eqref) (field eqref))))
  (type $object_process (sub final $object (struct
    (field (ref $descriptor))
    (field i64) (field i64) (field eqref) (field f64) (field eqref) (field eqref))))

  ;; A mutable reference.
  (type $ref (struct
    (field $content (mut eqref))
    ;; While it is being printed, the number of the call of `to_text` that does so; new ones have 0.
    (field $printed_by (mut i32))))

  ;; A `Buffer`: the first $count of $items are its elements, and the others are null.
  (type $slots (array (mut eqref)))
  (type $growing (struct
    (field $items (mut (ref $slots)))
    (field $count (mut i32))))

  ;; A function value.
  (type $function (sub (struct
    (field $arity i32)
    (field $code (ref func)))))
  ;; Its generic entry, by the number of arguments. Without any it is that of a `lazy` or `seq`.
  (type $code_0 (func (param (ref $function)) (result eqref)))
  (type $code_1 (func (param (ref $function) eqref) (result eqref)))
  (type $code_2 (func (param (ref $function) eqref eqref) (result eqref)))
  (type $code_3 (func (param (ref $function) eqref eqref eqref) (result eqref)))
  (type $code_4 (func (param (ref $function) eqref eqref eqref eqref) (result eqref)))
  (type $code_5 (func (param (ref $function) eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_6 (func (param (ref $function) eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_7 (func (param (ref $function) eqref eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $code_8 (func (param (ref $function) eqref eqref eqref eqref eqref eqref eqref eqref) (result eqref)))
  (type $arguments (array (mut eqref)))
  ;; How another store makes an object of one kind, see `copied_out`. A module that starts threads has one for each
  ;; kind that can cross, always in the same order.
  ;; Makes an object with this descriptor of the values from $base on, numbers in their boxes.
  (type $pack (func (param $descriptor (ref $descriptor)) (param $values (ref $arguments)) (param $base i32) (result (ref $object))))
  (type $kind (struct
    (field $descriptor (ref $descriptor))
    (field $pack (ref $pack))
    ;; 1 for a type that no file declares: each module has a descriptor of its own for it.
    (field $is_builtin i32)))
  (type $kinds (array (ref $kind)))
  (type $code_many (func (param (ref $function) (ref $arguments)) (result eqref)))
  ;; A value that is computed when it is first forced.
  (type $lazy (struct
    ;; Computes it: a function without parameters, which no program can call itself. Null once it has done so. Not the value tells that,
    ;; as an empty list is null.
    (field $body (mut (ref null $function)))
    (field $value (mut eqref))
    ;; The $era in which $body is running; 0 if it is not.
    (field $computed_in (mut i32))))
  ;; A sequence: a function without parameters that gives a new $frame, which no program can call itself.
  (type $seq (struct (field $body (ref $function))))
  (rec
    (type $next (func (param (ref $frame)) (result (ref null $frame))))
    ;; A traversal. What the body keeps follows in fields that only $next knows.
    (type $frame (sub (struct
      (field $next (ref $next))
      (field $segment (mut i32)) ;; where $next goes on
      (field $element (mut eqref))))))
  ;; A function that already has its first arguments.
  (type $partial (sub final $function (struct
    (field $arity i32)
    (field $code (ref func))
    (field $target (ref $function))
    (field $given (ref $arguments)))))

  ;; Asks the host whether Ctrl-C was pressed. Parameter: InterruptPhase; result: InterruptAnswer.
  (import "host" "poll" (func $poll (param $phase i32) (result i32)))

  ;; Shows a value of the prompt, given as text.
  (import "host" "prompt_show_text" (func $show_text (param $text (ref array))))
  ;; A float as a cell of a table has it: with one digit behind the point.
  (import "host" "prompt_format_cell" (func $format_cell (param f64) (result (ref array))))
  ;; The seconds to add to a time so that its calendar is that of whoever reads what the prompt shows; 0 if
  ;; that is no person. Parameter: seconds since 1970-01-01 00:00:00 UTC.
  (import "host" "prompt_zone_offset" (func $zone_offset (param $epoch i64) (result i64)))
  ;; Whether somebody shows tables: 1 or 0.
  (import "host" "prompt_shows_tables" (func $shows_tables (result i32)))
  ;; Shows a table by the numbers of the module and of the table there. $files is null, or the list if it is one
  ;; of files. Result: InterruptAnswer.
  (import "host" "prompt_show_table"
    (func $host_show_table
      (param $module i32) (param $table i32) (param $cells (ref array)) (param $files (ref null struct))
      (param $phase i32) (result i32)))
  ;; Writes text, an array of i8, to a Stream.
  (import "host" "write" (func $write (param $stream i32) (param $text (ref array))))
  ;; Prints, to standard error, the check of a module and mark that failed during cleanup.
  (import "host" "report_failure" (func $report_failure (param $module i32) (param $mark i32)))
  ;; Write the digits of a float into the start of a $string of at least 32 bytes; result: how many bytes.
  (import "host" "format_f32" (func $format_f32 (param f32 (ref array)) (result i32)))
  (import "host" "format_f64" (func $format_f64 (param f64 (ref array)) (result i32)))

  ;; Unlimited integers. ../BigintFunctions.hpp describes them.
  (import "host" "bigint_add"
    (func $host_add (param i32 i32 (ref array) i32 (ref array)) (result (ref array) i32 i32)))
  (import "host" "bigint_subtract"
    (func $host_subtract (param i32 i32 (ref array) i32 (ref array)) (result (ref array) i32 i32)))
  (import "host" "bigint_multiply"
    (func $host_multiply (param i32 i32 (ref array) i32 (ref array)) (result (ref array) i32 i32)))
  (import "host" "bigint_divide"
    (func $host_divide (param i32 i32 (ref array) i32 (ref array)) (result (ref array) i32 i32)))
  (import "host" "bigint_remainder"
    (func $host_remainder (param i32 i32 (ref array) i32 (ref array)) (result (ref array) i32 i32)))
  (import "host" "bigint_power"
    (func $host_power (param i32 i32 (ref array) i32 (ref array)) (result (ref array) i32 i32)))
  (import "host" "bigint_to_text"
    (func $host_to_text (param i32 i32 (ref array)) (result (ref array) i32)))
  (import "host" "bigint_to_f32" (func $host_to_f32 (param i32 (ref array)) (result f32)))
  (import "host" "bigint_to_f64" (func $host_to_f64 (param i32 (ref array)) (result f64)))
  (import "host" "bigint_from_f64" (func $host_from_f64 (param f64) (result (ref array) i32)))

  ;; Runs a `command` and waits for it: the number of the module it is in, and its number there. The operands
  ;; are an $arguments. Results: 1 if it failed, else 0; the code and the message of the `Error`, or 0 and the
  ;; captured output; and an InterruptAnswer.
  (import "host" "run_command"
    (func $host_run_command
      (param $module i32) (param $command i32) (param $operands (ref array)) (param $phase i32)
      (result i32 i64 (ref array) i32)))
  ;; The built-in functions of commands: a CommandFunction and its argument.
  (import "host" "command_text"
    (func $command_text (param $function i32) (param $text (ref array)) (result (ref array))))

  ;; What runs on other threads: ../Threads.hpp. A work is the calls of one function. $place is the number of the
  ;; function among those in its module that go to threads, and $held is what it uses from outside, as `copied_out`
  ;; writes it.
  (import "host" "thread_begin"
    (func $host_thread_begin (param $module i32) (param $place i32) (param $held (ref array)) (result i32)))
  ;; Adds calls that one thread makes one after the other. The arguments are as `copied_out` writes them.
  (import "host" "thread_give" (func $host_thread_give (param $work i32) (param $arguments (ref array))))
  ;; Waits for the results of the next `thread_give`. Results: as `enter`, and what the function returned.
  (import "host" "thread_take" (func $host_thread_take (param $work i32) (result i32 i32 i32 (ref array))))
  ;; Waits until fewer than $limit calls have not ended, and forgets the results of the others. Results: as `enter`.
  (import "host" "thread_wait"
    (func $host_thread_wait (param $work i32) (param $limit i32) (result i32 i32 i32)))
  ;; Ends a work, but also makes the calls that nobody has started, stopped from the beginning: each closes what was
  ;; handed over to it.
  (import "host" "thread_finish" (func $host_thread_finish (param $work i32)))
  ;; Ends a work, also one that is not complete: when it returns, no call of it runs any more.
  (import "host" "thread_end" (func $host_thread_end (param $work i32)))

  ;; The locks of a program: ../Locks.hpp. What one guards is as `copied_out` writes it. Results: a LockRefusal, or 0;
  ;; and what the lock guards.
  (import "host" "lock_make" (func $host_lock_make (param $content (ref array)) (param $level i64) (result i64)))
  (import "host" "lock_take" (func $host_lock_take (param $lock i64) (result i32 (ref array))))
  ;; Gives the lock back that was taken last: as it was, with another content, or broken.
  (import "host" "lock_leave" (func $host_lock_leave (param $lock i64)))
  (import "host" "lock_change" (func $host_lock_change (param $lock i64) (param $content (ref array))))
  (import "host" "lock_break" (func $host_lock_break (param $lock i64)))

  ;; Counts the calls of `recover`, from 1. A trap leaves the marks of all that was going on behind, as in a
  ;; $lazy; that they name an earlier era tells that they no longer hold.
  (global $era (mut i32) (i32.const 1))

  ;; A failed check: the number of the module it is in, and the number of its mark there. If this module itself
  ;; checked something, -1 and a RuntimeCheck.
  (tag $failure (export "failure") (param i32 i32))
  ;; The program ends itself: its exit code.
  (tag $exit (export "exit") (param i32))
  ;; An `exitWith` left the top-level statements of a session. The exit code.
  (tag $failed (param i32))

  ;; What stands in a global for a value that the shell has released, where null is a value: see readKept() in
  ;; ../../codegen. Elsewhere it is null.
  (global $released (export "released") (ref $cell) (struct.new $cell (ref.null eq) (ref.null $cell)))
  ;; Says that such a value was read.
  (func (export "value_released") (throw $failure (i32.const -1) (i32.const 1)))
  ;; The program was stopped by Ctrl-C. Generated code never throws it anew. A host function that calls back
  ;; does so with callBack() in ../HostFunctions.hpp, which lets this exception pass.
  (tag $cancelled (export "cancelled"))

  ;; How far `countdown` counts from one question for Ctrl-C to the next. It counts everything named above, not
  ;; only loop iterations.
  (global $interval i32 (i32.const 1024))
  ;; What is left of it until the next question.
  (global $countdown (export "countdown") (mut i32) (i32.const 1024))
  ;; 1 once a debugger wants the program to end. Only programs that were compiled for one look at it.
  (global $ask_everywhere (export "ask_everywhere") (mut i32) (i32.const 0))
  ;; How many cleanups are running, one within the other.
  (global $cleaning (mut i32) (i32.const 0))
  ;; 1 if Ctrl-C was pressed during cleanup, so that the program stops after it.
  (global $stop_later (mut i32) (i32.const 0))
  ;; 1 while a cleanup is running, and after it for as long as an exception is under way: a press is then no
  ;; longer one that came before all cleanup. 0 while the program runs normally.
  (global $cleanup_started (mut i32) (i32.const 0))
  ;; 1 while a debugger evaluates something in the paused program: see `begin_look`.
  (global $looking (mut i32) (i32.const 0))
  ;; What `begin_look` has set aside.
  (global $kept_countdown (mut i32) (i32.const 0))
  (global $kept_cleaning (mut i32) (i32.const 0))
  (global $kept_stop_later (mut i32) (i32.const 0))
  (global $kept_cleanup_started (mut i32) (i32.const 0))
  ;; 1 while a value that the prompt shows is turned into text: a DateTime is then in the reader's time.
  (global $for_reader (mut i32) (i32.const 0))

  ;; Asks the host in the phase $phase and does what it answers. Throws `cancelled` only while Running.
  (func $ask (param $phase i32)
    (global.set $countdown (global.get $interval))
    (call $obey (call $poll (local.get $phase)) (local.get $phase)))

  ;; Does what the host answered in the phase $phase.
  (func $obey (export "obey") (param $answer i32) (param $phase i32)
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

  ;; Asks for Ctrl-C. Called when the countdown has reached zero, which it sets back. A program under a debugger
  ;; calls it everywhere while $ask_everywhere is set: see InterruptChecks in ../../codegen/Compiler.hpp.
  (func $check (export "check")
    (call $ask (call $phase)))

  ;; The phase the program is in: Cleanup or Running.
  (func $phase (export "phase") (result i32)
    (select (i32.const 2) (i32.const 0) (global.get $cleaning)))

  ;; Counts for the next question for Ctrl-C.
  (func $count
    (global.set $countdown (i32.sub (global.get $countdown) (i32.const 1)))
    (if (i32.eqz (global.get $countdown)) (then (call $check))))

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
  (func $end_cleanup (export "end_cleanup")
    (global.set $cleaning (i32.sub (global.get $cleaning) (i32.const 1))))

  ;; Called after the cleanup of a body that ended normally: throws `cancelled` if Ctrl-C was pressed
  ;; meanwhile, once no cleanup is running any more.
  (func $cleaned (export "cleaned")
    (if (global.get $cleaning) (then (return)))
    (if (global.get $stop_later)
      (then
        (global.set $stop_later (i32.const 0))
        ;; $cleanup_started stays 1: the user was told that cleanup is running, so a press from now on is
        ;; meant for cleanup.
        (throw $cancelled)))
    (global.set $cleanup_started (i32.const 0)))

  ;; Drops an exception that a cleanup threw while another one was under way: prints it if it is a failed check.
  (func (export "print_dropped") (param $exception exnref)
    (block $other
      (block $failed (result i32 i32)
        (try_table (catch $failure $failed) (catch_all $other)
          (throw_ref (local.get $exception)))
        (unreachable))
      (call $report_failure)))

  ;; Whether an exception is an `exit`: 1 or 0.
  (func (export "is_exit") (param $exception exnref) (result i32)
    (block $other
      (block $exit (result i32)
        (try_table (catch $exit $exit) (catch_all $other)
          (throw_ref (local.get $exception)))
        (unreachable))
      (return (i32.const 1)))
    (i32.const 0))

  ;; Prints what a closing function returned if it is an `Error`.
  (func $print_error (export "print_error") (param $result (ref $object)) (local $fields (ref $values))
    (if (i32.eqz (call $case_number (local.get $result))) (then (return)))
    (call $write_line (i32.const 1)
      (array.get $values (call $fields_of (local.get $result)) (i32.const 0))))

  ;; The text of the `Error` that left the top-level statements. Null if there is none. The host fetches it when
  ;; the program has ended, however it did, and prints it if nobody else shows it.
  (global $last_words (mut (ref null $string)) (ref.null $string))
  ;; The exit code after an `Error` or a `None` left them.
  (global $last_code (mut i32) (i32.const 1))
  ;; Notes that an `exitWith` leaves the top-level statements with $value, an `Error` or a `None`.
  (func (export "leaving_main") (param $value (ref $object)) (local $fields (ref $values))
    (global.set $last_code (i32.const 1))
    (local.set $fields (call $fields_of (local.get $value)))
    (if (array.len (local.get $fields))
      (then
        (global.set $last_words (call $line_of (array.get $values (local.get $fields) (i32.const 0)))))))
  ;; The same for an `Error` with the built-in record, which has a code and a message. $place is where the
  ;; `exitWith` stands: what the text starts with.
  (func (export "leaving_main_from") (param $value (ref $object)) (param $place (ref $string))
    (local $error (ref $object)) (local $text (ref $buffer))
    (local.set $error
      (ref.cast (ref $object) (array.get $values (call $fields_of (local.get $value)) (i32.const 0))))
    (global.set $last_code (call $exit_code (call $number_in (local.get $error) (i32.const 0))))
    ;; It must not look as if the script had succeeded.
    (if (i32.eqz (global.get $last_code)) (then (global.set $last_code (i32.const 1))))
    (local.set $text (call $new_buffer))
    (call $append_text (local.get $text) (local.get $place))
    (call $append_text (local.get $text)
      (ref.cast (ref $string) (array.get $values (call $fields_of (local.get $error)) (i32.const 1))))
    (call $append_byte (local.get $text) (i32.const 10))
    (global.set $last_words (call $text_of (local.get $text))))
  ;; Ends the program after that, once all cleanup has run.
  (func (export "leave_main") (throw $exit (global.get $last_code)))
  ;; The same for a module or a session: whoever has loaded it decides what follows.
  (func (export "leave_loaded") (throw $failed (global.get $last_code)))
  ;; For the host, after each `enter` that returned: the text, with a line feed at its end, or null.
  (func (export "take_last_words") (result (ref null $string))
    (global.get $last_words)
    (global.set $last_words (ref.null $string)))

  ;; The built-in exit.
  (func (export "exit_with") (param $code i64) (result eqref)
    (throw $exit (call $exit_code (local.get $code))))
  ;; A code that no process can end with becomes 255.
  (func $exit_code (param $code i64) (result i32)
    (select
      (i32.wrap_i64 (local.get $code))
      (i32.const 255)
      (i64.le_u (local.get $code) (i64.const 255))))

  ;; ---- Commands

  ;; Runs a `command`. Results: 1 if it failed, else 0; then the code and the message of the `Error`, or 0 and
  ;; the captured output.
  (func (export "run_command")
    (param $module i32) (param $command i32) (param $operands (ref $arguments))
    (result i32 i64 (ref $string))
    (local $phase i32) (local $answer i32)
    (local $failed i32) (local $code i64) (local $text (ref array))
    ;; A press from before the command is none that its programs could have handled.
    (call $check)
    (local.set $phase (call $phase))
    (call $host_run_command
      (local.get $module) (local.get $command) (local.get $operands) (local.get $phase))
    (local.set $answer)
    (local.set $text)
    (local.set $code)
    (local.set $failed)
    (call $obey (local.get $answer) (local.get $phase))
    (local.get $failed)
    (local.get $code)
    (ref.cast (ref $string) (local.get $text)))

  ;; The built-ins Command.quote, Command.home and Command.endLine.
  (func (export "command_quote") (param $text (ref $string)) (result (ref $string))
    (ref.cast (ref $string) (call $command_text (i32.const 0) (local.get $text))))
  (func (export "command_home") (param $text (ref $string)) (result (ref $string))
    (ref.cast (ref $string) (call $command_text (i32.const 1) (local.get $text))))
  (func (export "command_end_line") (param $text (ref $string)) (result (ref $string))
    (ref.cast (ref $string) (call $command_text (i32.const 2) (local.get $text))))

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

  ;; ---- Unlimited integers
  ;;
  ;; What fits into one digit is computed here, everything else by the host.

  ;; The number with the magnitude $value.
  (func $bigint_of (param $value i64) (param $negative i32) (result (ref $bigint))
    (if (i64.eqz (local.get $value))
      (then (return (struct.new $bigint (i32.const 0) (array.new_fixed $magnitude 0)))))
    (struct.new $bigint
      (local.get $negative)
      (if (result (ref $magnitude)) (i64.eqz (i64.shr_u (local.get $value) (i64.const 32)))
        (then (array.new_fixed $magnitude 1 (i32.wrap_i64 (local.get $value))))
        (else
          (array.new_fixed $magnitude 2
            (i32.wrap_i64 (local.get $value))
            (i32.wrap_i64 (i64.shr_u (local.get $value) (i64.const 32))))))))
  (func $bigint_from_i64 (export "bigint_from_i64") (param $value i64) (result (ref $bigint))
    (if (result (ref $bigint)) (i64.lt_s (local.get $value) (i64.const 0))
      ;; The smallest number stays as it is, which is right as an unsigned one.
      (then (call $bigint_of (i64.sub (i64.const 0) (local.get $value)) (i32.const 1)))
      (else (call $bigint_of (local.get $value) (i32.const 0)))))
  (func (export "bigint_from_u64") (param $value i64) (result (ref $bigint))
    (call $bigint_of (local.get $value) (i32.const 0)))

  ;; How many digits $value has.
  (func $size_of (param $value (ref $bigint)) (result i32)
    (array.len (struct.get $bigint $digits (local.get $value))))
  ;; The digit $index of $value; 0 if it has fewer.
  (func $digit_of (param $value (ref $bigint)) (param $index i32) (result i64)
    (if (result i64) (i32.lt_u (local.get $index) (call $size_of (local.get $value)))
      (then
        (i64.extend_i32_u
          (array.get $magnitude (struct.get $bigint $digits (local.get $value)) (local.get $index))))
      (else (i64.const 0))))

  ;; The lowest 64 bits of $value, a negative one in two's complement.
  (func $lowest_bits (param $value (ref $bigint)) (result i64)
    (local $bits i64)
    (local.set $bits
      (i64.or
        (call $digit_of (local.get $value) (i32.const 0))
        (i64.shl (call $digit_of (local.get $value) (i32.const 1)) (i64.const 32))))
    (select
      (i64.sub (i64.const 0) (local.get $bits))
      (local.get $bits)
      (struct.get $bigint $negative (local.get $value))))
  ;; The lowest 64 bits of $value, and 1 if it does not fit into the type, otherwise 0.
  (func (export "bigint_to_i64") (param $value (ref $bigint)) (result i64 i32)
    (local $bits i64)
    (local.set $bits (call $lowest_bits (local.get $value)))
    (local.get $bits)
    (i32.or
      (i32.gt_u (call $size_of (local.get $value)) (i32.const 2))
      (i32.ne
        (i64.lt_s (local.get $bits) (i64.const 0))
        (struct.get $bigint $negative (local.get $value)))))
  (func (export "bigint_to_u64") (param $value (ref $bigint)) (result i64 i32)
    (call $lowest_bits (local.get $value))
    (i32.or
      (i32.gt_u (call $size_of (local.get $value)) (i32.const 2))
      (struct.get $bigint $negative (local.get $value))))

  (func (export "bigint_to_f32") (param $value (ref $bigint)) (result f32)
    (call $count_many (call $size_of (local.get $value)))
    (call $host_to_f32
      (struct.get $bigint $negative (local.get $value)) (struct.get $bigint $digits (local.get $value))))
  (func (export "bigint_to_f64") (param $value (ref $bigint)) (result f64)
    (call $count_many (call $size_of (local.get $value)))
    (call $host_to_f64
      (struct.get $bigint $negative (local.get $value)) (struct.get $bigint $digits (local.get $value))))
  ;; $value without its fraction. It has to be finite.
  (func (export "bigint_from_f64") (param $value f64) (result (ref $bigint))
    (call $made (call $host_from_f64 (local.get $value)) (i32.const 0)))

  ;; Whether both numbers have at most one digit.
  (func $both_small (param $left (ref $bigint)) (param $right (ref $bigint)) (result i32)
    (i32.and
      (i32.le_u (call $size_of (local.get $left)) (i32.const 1))
      (i32.le_u (call $size_of (local.get $right)) (i32.const 1))))
  ;; Counts for the next question for Ctrl-C, more for longer numbers: the host asks only in operations that
  ;; are long themselves, not after many shorter ones.
  (func $count_digits (param $left (ref $bigint)) (param $right (ref $bigint))
    (call $count_many
      (i32.add (call $size_of (local.get $left)) (call $size_of (local.get $right)))))
  ;; The same for $steps digits.
  (func $count_many (param $steps i32)
    (global.set $countdown (i32.sub (global.get $countdown) (local.get $steps)))
    (if (i32.le_s (global.get $countdown) (i32.const 0)) (then (call $check))))
  ;; The number that the host made, after doing what it answered.
  (func $made (param $digits (ref array)) (param $negative i32) (param $answer i32) (result (ref $bigint))
    (call $obey (local.get $answer) (call $phase))
    (struct.new $bigint (local.get $negative) (ref.cast (ref $magnitude) (local.get $digits))))
  (func $bigint_add (export "bigint_add") (param $left (ref $bigint)) (param $right (ref $bigint)) (result (ref $bigint))
    (if (call $both_small (local.get $left) (local.get $right))
      (then
        (return
          (call $bigint_from_i64
            (i64.add (call $lowest_bits (local.get $left)) (call $lowest_bits (local.get $right)))))))
    (call $count_digits (local.get $left) (local.get $right))
    (call $made
      (call $host_add
        (call $phase)
        (struct.get $bigint $negative (local.get $left)) (struct.get $bigint $digits (local.get $left))
        (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $digits (local.get $right)))))
  (func $bigint_sub (export "bigint_sub") (param $left (ref $bigint)) (param $right (ref $bigint)) (result (ref $bigint))
    (if (call $both_small (local.get $left) (local.get $right))
      (then
        (return
          (call $bigint_from_i64
            (i64.sub (call $lowest_bits (local.get $left)) (call $lowest_bits (local.get $right)))))))
    (call $count_digits (local.get $left) (local.get $right))
    (call $made
      (call $host_subtract
        (call $phase)
        (struct.get $bigint $negative (local.get $left)) (struct.get $bigint $digits (local.get $left))
        (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $digits (local.get $right)))))
  (func (export "bigint_mul") (param $left (ref $bigint)) (param $right (ref $bigint)) (result (ref $bigint))
    (if (call $both_small (local.get $left) (local.get $right))
      (then
        (return
          (call $bigint_of
            (i64.mul
              (call $digit_of (local.get $left) (i32.const 0)) (call $digit_of (local.get $right) (i32.const 0)))
            (i32.xor
              (struct.get $bigint $negative (local.get $left))
              (struct.get $bigint $negative (local.get $right)))))))
    (call $count_digits (local.get $left) (local.get $right))
    (call $made
      (call $host_multiply
        (call $phase)
        (struct.get $bigint $negative (local.get $left)) (struct.get $bigint $digits (local.get $left))
        (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $digits (local.get $right)))))
  (func (export "bigint_div") (param $left (ref $bigint)) (param $right (ref $bigint)) (result (ref $bigint))
    (if (call $both_small (local.get $left) (local.get $right))
      (then
        (return
          (call $bigint_from_i64
            (i64.div_s (call $lowest_bits (local.get $left)) (call $lowest_bits (local.get $right)))))))
    (call $count_digits (local.get $left) (local.get $right))
    (call $made
      (call $host_divide
        (call $phase)
        (struct.get $bigint $negative (local.get $left)) (struct.get $bigint $digits (local.get $left))
        (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $digits (local.get $right)))))
  (func (export "bigint_mod") (param $left (ref $bigint)) (param $right (ref $bigint)) (result (ref $bigint))
    (if (call $both_small (local.get $left) (local.get $right))
      (then
        (return
          (call $bigint_from_i64
            (i64.rem_s (call $lowest_bits (local.get $left)) (call $lowest_bits (local.get $right)))))))
    (call $count_digits (local.get $left) (local.get $right))
    (call $made
      (call $host_remainder
        (call $phase)
        (struct.get $bigint $negative (local.get $left)) (struct.get $bigint $digits (local.get $left))
        (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $digits (local.get $right)))))
  (func (export "bigint_pow") (param $left (ref $bigint)) (param $right (ref $bigint)) (result (ref $bigint))
    (local $power (ref $bigint))
    (call $count_digits (local.get $left) (local.get $right))
    (local.set $power
      (call $made
        (call $host_power
          (call $phase)
          (struct.get $bigint $negative (local.get $left)) (struct.get $bigint $digits (local.get $left))
          (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $digits (local.get $right)))))
    ;; It can be much longer than both operands.
    (call $count_many (call $size_of (local.get $power)))
    (local.get $power))
  (func (export "bigint_negate") (param $value (ref $bigint)) (result (ref $bigint))
    (if (i32.eqz (call $size_of (local.get $value))) (then (return (local.get $value))))
    (struct.new $bigint
      (i32.eqz (struct.get $bigint $negative (local.get $value)))
      (struct.get $bigint $digits (local.get $value))))

  ;; How $left and $right compare: below 0, 0 or above 0 if $left is less, equal or greater.
  (func $compare_bigints (export "compare_bigints") (param $left (ref $bigint)) (param $right (ref $bigint)) (result i32)
    (local $index i32) (local $difference i32)
    (local.set $difference
      (i32.sub
        (struct.get $bigint $negative (local.get $right)) (struct.get $bigint $negative (local.get $left))))
    (if (local.get $difference) (then (return (local.get $difference))))
    ;; The one with more digits has the larger magnitude, otherwise the first difference decides.
    (local.set $index (call $size_of (local.get $left)))
    (local.set $difference (i32.sub (local.get $index) (call $size_of (local.get $right))))
    (block $end
      (br_if $end (local.get $difference))
      (if (i32.gt_u (local.get $index) (i32.const 1))
        (then (call $count_digits (local.get $left) (local.get $right))))
      (loop $next
        (br_if $end (i32.eqz (local.get $index)))
        (local.set $index (i32.sub (local.get $index) (i32.const 1)))
        (local.set $difference
          (call $compare_digits
            (call $digit_of (local.get $left) (local.get $index))
            (call $digit_of (local.get $right) (local.get $index))))
        (br_if $next (i32.eqz (local.get $difference)))))
    ;; Of two negative numbers the one with the larger magnitude is less.
    (select
      (i32.sub (i32.const 0) (local.get $difference))
      (local.get $difference)
      (struct.get $bigint $negative (local.get $left))))
  (func $compare_digits (param $left i64) (param $right i64) (result i32)
    (i32.sub
      (i64.gt_u (local.get $left) (local.get $right)) (i64.lt_u (local.get $left) (local.get $right))))

  (func $bigint_text (param $value (ref $bigint)) (result (ref $string))
    (local $text (ref array)) (local $answer i32)
    (if (i32.le_u (call $size_of (local.get $value)) (i32.const 1))
      (then (return (call $signed_digits (call $lowest_bits (local.get $value))))))
    (call $count_digits (local.get $value) (local.get $value))
    (call $host_to_text
      (call $phase)
      (struct.get $bigint $negative (local.get $value))
      (struct.get $bigint $digits (local.get $value)))
    (local.set $answer)
    (local.set $text)
    (call $obey (local.get $answer) (call $phase))
    (ref.cast (ref $string) (local.get $text)))

  ;; ---- Text

  ;; The value ().
  (global $the_unit (export "unit") (ref $unit) (struct.new $unit))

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
  (func $new_string (export "new_string") (param $length i64) (result (ref $string))
    (array.new_default $string
      (select
        (i32.wrap_i64 (local.get $length))
        (i32.const -1)
        (i64.le_u (local.get $length) (i64.const 0xffffffff)))))

  ;; How $left and $right compare by their bytes: below 0, 0 or above 0 if $left is less, equal or greater.
  (func $compare_strings (export "compare_strings") (param $left (ref $string)) (param $right (ref $string)) (result i32)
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
  (func $equal_strings (export "equal_strings") (param $left (ref $string)) (param $right (ref $string)) (result i32)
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

  ;; The pieces that printed values are made of.
  (global $t_true (ref $string) (array.new_fixed $string 4 (i32.const 116) (i32.const 114) (i32.const 117) (i32.const 101))) ;; true
  (global $t_false (ref $string) (array.new_fixed $string 5 (i32.const 102) (i32.const 97) (i32.const 108) (i32.const 115) (i32.const 101))) ;; false
  (global $t_growing (ref $string) ;; <Buffer>
    (array.new_fixed $string 8
      (i32.const 60) (i32.const 66) (i32.const 117) (i32.const 102)
      (i32.const 102) (i32.const 101) (i32.const 114) (i32.const 62)))
  (global $t_unit (ref $string) (array.new_fixed $string 2 (i32.const 40) (i32.const 41))) ;; ()
  (global $t_lazy (ref $string) (array.new_fixed $string 6 (i32.const 60) (i32.const 108) (i32.const 97) (i32.const 122) (i32.const 121) (i32.const 62))) ;; <lazy>
  (global $t_seq (ref $string) (array.new_fixed $string 5 (i32.const 60) (i32.const 115) (i32.const 101) (i32.const 113) (i32.const 62))) ;; <seq>
  (global $t_ref (ref $string) (array.new_fixed $string 4 (i32.const 114) (i32.const 101) (i32.const 102) (i32.const 32))) ;; ref 
  (global $t_open_ref (ref $string) (array.new_fixed $string 7 (i32.const 114) (i32.const 101) (i32.const 102) (i32.const 32) (i32.const 226) (i32.const 128) (i32.const 166))) ;; ref …
  (global $t_function (ref $string) ;; <function>
    (array.new_fixed $string 10
      (i32.const 60) (i32.const 102) (i32.const 117) (i32.const 110) (i32.const 99)
      (i32.const 116) (i32.const 105) (i32.const 111) (i32.const 110) (i32.const 62)))
  (global $t_d (ref $string) (array.new_fixed $string 1 (i32.const 100))) ;; d
  (global $t_h (ref $string) (array.new_fixed $string 1 (i32.const 104))) ;; h
  (global $t_m (ref $string) (array.new_fixed $string 1 (i32.const 109))) ;; m
  (global $t_s (ref $string) (array.new_fixed $string 1 (i32.const 115))) ;; s
  (global $t_ms (ref $string) (array.new_fixed $string 2 (i32.const 109) (i32.const 115))) ;; ms
  (global $t_b (ref $string) (array.new_fixed $string 2 (i32.const 32) (i32.const 66))) ;;  B
  (global $t_kb (ref $string) (array.new_fixed $string 3 (i32.const 32) (i32.const 75) (i32.const 66))) ;;  KB
  (global $t_mb (ref $string) (array.new_fixed $string 3 (i32.const 32) (i32.const 77) (i32.const 66))) ;;  MB
  (global $t_gb (ref $string) (array.new_fixed $string 3 (i32.const 32) (i32.const 71) (i32.const 66))) ;;  GB
  (global $t_tb (ref $string) (array.new_fixed $string 3 (i32.const 32) (i32.const 84) (i32.const 66))) ;;  TB
  (global $t_empty_list (ref $string) (array.new_fixed $string 2 (i32.const 91) (i32.const 93))) ;; []
  (global $t_open_list (ref $string) (array.new_fixed $string 1 (i32.const 91))) ;; [
  (global $t_close_list (ref $string) (array.new_fixed $string 1 (i32.const 93))) ;; ]
  (global $t_open (ref $string) (array.new_fixed $string 1 (i32.const 40))) ;; (
  (global $t_close (ref $string) (array.new_fixed $string 1 (i32.const 41))) ;; )
  (global $t_open_record (ref $string) (array.new_fixed $string 2 (i32.const 123) (i32.const 32))) ;; { 
  (global $t_close_record (ref $string) (array.new_fixed $string 2 (i32.const 32) (i32.const 125))) ;;  }
  (global $t_space (ref $string) (array.new_fixed $string 1 (i32.const 32))) ;;  
  (global $t_close_brace (ref $string) (array.new_fixed $string 1 (i32.const 125))) ;; }
  (global $t_comma (ref $string) (array.new_fixed $string 2 (i32.const 44) (i32.const 32))) ;; , 
  (global $t_semicolon (ref $string) (array.new_fixed $string 2 (i32.const 59) (i32.const 32))) ;; ; 
  (global $t_equals (ref $string) (array.new_fixed $string 3 (i32.const 32) (i32.const 61) (i32.const 32))) ;;  = 

  ;; Text that grows.
  (type $buffer (struct
    (field $text (mut (ref $string)))
    (field $length (mut i32))))
  (func $new_buffer (result (ref $buffer))
    (struct.new $buffer (array.new_default $string (i32.const 32)) (i32.const 0)))
  (func $append_text (param $buffer (ref $buffer)) (param $text (ref $string))
    (call $append_part
      (local.get $buffer) (local.get $text) (i32.const 0) (array.len (local.get $text))))
  ;; Appends $count bytes of $text from $start on.
  (func $append_part
    (param $buffer (ref $buffer)) (param $text (ref $string)) (param $start i32) (param $count i32)
    (local $length i32) (local $needed i64) (local $larger (ref $string))
    (local.set $length (struct.get $buffer $length (local.get $buffer)))
    ;; In 64 bits, as this can be more than an array can have.
    (local.set $needed
      (i64.add
        (i64.extend_i32_u (local.get $length))
        (i64.extend_i32_u (local.get $count))))
    (if (i64.gt_u
          (local.get $needed)
          (i64.extend_i32_u (array.len (struct.get $buffer $text (local.get $buffer)))))
      (then
        (local.set $larger (call $new_string (i64.mul (local.get $needed) (i64.const 2))))
        (array.copy $string $string
          (local.get $larger) (i32.const 0)
          (struct.get $buffer $text (local.get $buffer)) (i32.const 0) (local.get $length))
        (struct.set $buffer $text (local.get $buffer) (local.get $larger))))
    (array.copy $string $string
      (struct.get $buffer $text (local.get $buffer)) (local.get $length)
      (local.get $text) (local.get $start) (local.get $count))
    (struct.set $buffer $length (local.get $buffer) (i32.wrap_i64 (local.get $needed))))
  (func $append_byte (param $buffer (ref $buffer)) (param $byte i32)
    (call $append_text (local.get $buffer) (array.new_fixed $string 1 (local.get $byte))))
  ;; What $buffer holds.
  (func $text_of (param $buffer (ref $buffer)) (result (ref $string))
    (call $resized
      (struct.get $buffer $text (local.get $buffer))
      (struct.get $buffer $length (local.get $buffer))
      (i32.const 0)))

  ;; The escape of the control character $code: \u{...} with as few digits as possible. $code is below 256.
  (func $append_code (param $buffer (ref $buffer)) (param $code i32)
    (local $digit i32) (local $shift i32)
    (call $append_byte (local.get $buffer) (i32.const 92)) ;; \
    (call $append_byte (local.get $buffer) (i32.const 117)) ;; u
    (call $append_byte (local.get $buffer) (i32.const 123)) ;; {
    (local.set $shift (select (i32.const 4) (i32.const 0) (i32.ge_u (local.get $code) (i32.const 16))))
    (loop $next
      (local.set $digit
        (i32.and (i32.shr_u (local.get $code) (local.get $shift)) (i32.const 15)))
      (call $append_byte (local.get $buffer)
        (i32.add
          (local.get $digit)
          ;; 0 or, for the digits from 10 on, a
          (select (i32.const 48) (i32.const 87) (i32.lt_u (local.get $digit) (i32.const 10)))))
      (if (local.get $shift)
        (then
          (local.set $shift (i32.const 0))
          (br $next))))
    (call $append_byte (local.get $buffer) (i32.const 125))) ;; }

  ;; $text in quotes and with escapes. What needs none is copied in one go. Counts for Ctrl-C with every escape
  ;; and every 4096 bytes.
  (func $quoted (param $text (ref $string)) (result (ref $string))
    (local $buffer (ref $buffer)) (local $index i32) (local $byte i32) (local $escape i32)
    ;; The first byte not written yet, and how many bytes the character that needs an escape has.
    (local $start i32) (local $size i32)
    (local.set $buffer (struct.new $buffer
      (call $new_string
        (i64.add (i64.extend_i32_u (array.len (local.get $text))) (i64.const 2)))
      (i32.const 0)))
    (call $append_byte (local.get $buffer) (i32.const 34))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $text))))
        (if (i32.eqz (i32.and (local.get $index) (i32.const 4095))) (then (call $count)))
        (local.set $byte (array.get_u $string (local.get $text) (local.get $index)))
        (local.set $escape (i32.const 0))
        (local.set $size (i32.const 0))
        (if (i32.or
              (i32.eq (local.get $byte) (i32.const 34)) (i32.eq (local.get $byte) (i32.const 92)))
          (then (local.set $escape (local.get $byte)) (local.set $size (i32.const 1))))
        (if (i32.or
              (i32.lt_u (local.get $byte) (i32.const 32)) (i32.eq (local.get $byte) (i32.const 127)))
          (then (local.set $size (i32.const 1))))
        (if (i32.eq (local.get $byte) (i32.const 10)) (then (local.set $escape (i32.const 110)))) ;; n
        (if (i32.eq (local.get $byte) (i32.const 9)) (then (local.set $escape (i32.const 116)))) ;; t
        (if (i32.eq (local.get $byte) (i32.const 13)) (then (local.set $escape (i32.const 114)))) ;; r
        ;; U+0080 to U+009F are C2 80 to C2 9F. A string is valid UTF-8, so a byte follows.
        (if (i32.eq (local.get $byte) (i32.const 0xc2))
          (then
            (local.set $byte
              (array.get_u $string (local.get $text) (i32.add (local.get $index) (i32.const 1))))
            (if (i32.lt_u (local.get $byte) (i32.const 0xa0))
              (then (local.set $size (i32.const 2))))))
        (if (i32.eqz (local.get $size))
          (then
            (local.set $index (i32.add (local.get $index) (i32.const 1)))
            (br $next)))
        (call $count)
        (call $append_part
          (local.get $buffer) (local.get $text) (local.get $start)
          (i32.sub (local.get $index) (local.get $start)))
        (if (local.get $escape)
          (then
            (call $append_byte (local.get $buffer) (i32.const 92))
            (call $append_byte (local.get $buffer) (local.get $escape)))
          (else (call $append_code (local.get $buffer) (local.get $byte))))
        (local.set $index (i32.add (local.get $index) (local.get $size)))
        (local.set $start (local.get $index))
        (br $next)))
    (call $append_part
      (local.get $buffer) (local.get $text) (local.get $start)
      (i32.sub (local.get $index) (local.get $start)))
    (call $append_byte (local.get $buffer) (i32.const 34))
    (call $text_of (local.get $buffer)))

  ;; The number in field $field of an object, which is an i64.
  (func $number_in (param $object (ref $object)) (param $field i32) (result i64)
    (call $integer_in (array.get $values (call $fields_of (local.get $object)) (local.get $field))))
  (func $fields_of (param $object (ref $object)) (result (ref $values))
    (call_ref $unpack
      (local.get $object)
      (struct.get $descriptor $unpack (struct.get $object $descriptor (local.get $object)))))

  ;; A Size of $bytes bytes, with at most one digit after the point.
  (func $size_text (param $bytes i64) (result (ref $string))
    (local $buffer (ref $buffer)) (local $unit i64) (local $name (ref $string)) (local $tenths i64)
    (local.set $buffer (call $new_buffer))
    (local.set $unit (i64.const 1))
    (local.set $name (global.get $t_b))
    (if (i64.ge_s (local.get $bytes) (i64.const 0x400))
      (then (local.set $unit (i64.const 0x400)) (local.set $name (global.get $t_kb))))
    (if (i64.ge_s (local.get $bytes) (i64.const 0x100000))
      (then (local.set $unit (i64.const 0x100000)) (local.set $name (global.get $t_mb))))
    (if (i64.ge_s (local.get $bytes) (i64.const 0x40000000))
      (then (local.set $unit (i64.const 0x40000000)) (local.set $name (global.get $t_gb))))
    (if (i64.ge_s (local.get $bytes) (i64.const 0x10000000000))
      (then (local.set $unit (i64.const 0x10000000000)) (local.set $name (global.get $t_tb))))
    (call $append_text (local.get $buffer)
      (call $signed_digits (i64.div_s (local.get $bytes) (local.get $unit))))
    (local.set $tenths
      (i64.div_s
        (i64.mul (i64.rem_s (local.get $bytes) (local.get $unit)) (i64.const 10))
        (local.get $unit)))
    (if (i64.ne (local.get $tenths) (i64.const 0))
      (then
        (call $append_byte (local.get $buffer) (i32.const 46))
        (call $append_text (local.get $buffer) (call $signed_digits (local.get $tenths)))))
    (call $append_text (local.get $buffer) (local.get $name))
    (call $text_of (local.get $buffer)))

  ;; Appends how often $unit is in $rest, and its name, unless it is not in it at all; result: what is left.
  (func $append_unit
    (param $buffer (ref $buffer)) (param $rest i64) (param $unit i64) (param $name (ref $string))
    (result i64)
    (local $length i32)
    (if (i64.ge_u (local.get $rest) (local.get $unit))
      (then
        (local.set $length (struct.get $buffer $length (local.get $buffer)))
        ;; A space after another unit, but not after the sign.
        (if (local.get $length)
          (then
            (if (i32.ne
                  (array.get_u $string
                    (struct.get $buffer $text (local.get $buffer))
                    (i32.sub (local.get $length) (i32.const 1)))
                  (i32.const 45))
              (then (call $append_text (local.get $buffer) (global.get $t_space))))))
        (call $append_text (local.get $buffer)
          (call $digits (i64.div_u (local.get $rest) (local.get $unit)) (i32.const 0)))
        (call $append_text (local.get $buffer) (local.get $name))))
    (i64.rem_u (local.get $rest) (local.get $unit)))

  ;; A TimeSpan of $rest milliseconds.
  (func $time_span_text (param $rest i64) (result (ref $string))
    (local $buffer (ref $buffer))
    (local.set $buffer (call $new_buffer))
    (if (i64.eqz (local.get $rest))
      (then
        (call $append_byte (local.get $buffer) (i32.const 48))
        (call $append_text (local.get $buffer) (global.get $t_ms))))
    (if (i64.lt_s (local.get $rest) (i64.const 0))
      (then
        (call $append_byte (local.get $buffer) (i32.const 45))
        ;; The smallest number stays as it is, which is right as an unsigned one.
        (local.set $rest (i64.sub (i64.const 0) (local.get $rest)))))
    (local.set $rest
      (call $append_unit
        (local.get $buffer) (local.get $rest) (i64.const 86400000) (global.get $t_d)))
    (local.set $rest
      (call $append_unit
        (local.get $buffer) (local.get $rest) (i64.const 3600000) (global.get $t_h)))
    (local.set $rest
      (call $append_unit
        (local.get $buffer) (local.get $rest) (i64.const 60000) (global.get $t_m)))
    (local.set $rest
      (call $append_unit
        (local.get $buffer) (local.get $rest) (i64.const 1000) (global.get $t_s)))
    (drop
      (call $append_unit (local.get $buffer) (local.get $rest) (i64.const 1) (global.get $t_ms)))
    (call $text_of (local.get $buffer)))

  ;; Appends $value, which is not negative, with at least $width digits.
  (func $append_padded (param $buffer (ref $buffer)) (param $value i64) (param $width i32)
    (local $digits (ref $string))
    (local.set $digits (call $digits (local.get $value) (i32.const 0)))
    (if (i32.lt_u (array.len (local.get $digits)) (local.get $width))
      (then
        (call $append_text (local.get $buffer)
          (array.new $string
            (i32.const 48) (i32.sub (local.get $width) (array.len (local.get $digits)))))))
    (call $append_text (local.get $buffer) (local.get $digits)))

  ;; $left divided by $right, which is positive, rounded down.
  (func $divided_down (param $left i64) (param $right i64) (result i64)
    (i64.sub
      (i64.div_s (local.get $left) (local.get $right))
      (i64.extend_i32_u
        (i64.lt_s (i64.rem_s (local.get $left) (local.get $right)) (i64.const 0)))))

  ;; The DateTime $epoch, in seconds since 1970-01-01 00:00:00 UTC, as YYYY-MM-DD HH:MM:SS.
  ;;
  ;; The calendar is that of https://howardhinnant.github.io/date_algorithms.html#civil_from_days: years that
  ;; start in March have their leap day at the end, and an era of 400 years always has 146097 days.
  (func $date_time_text (param $epoch i64) (result (ref $string))
    (local $buffer (ref $buffer)) (local $second i64) (local $era i64) (local $day i64) (local $year i64)
    (local $month i64)
    (local.set $buffer (call $new_buffer))
    (local.set $day (call $divided_down (local.get $epoch) (i64.const 86400)))
    (local.set $second (i64.sub (local.get $epoch) (i64.mul (local.get $day) (i64.const 86400))))
    ;; From 0000-03-01 on.
    (local.set $day (i64.add (local.get $day) (i64.const 719468)))
    (local.set $era (call $divided_down (local.get $day) (i64.const 146097)))
    (local.set $day (i64.sub (local.get $day) (i64.mul (local.get $era) (i64.const 146097))))
    ;; The year of the era, then the day of the year.
    (local.set $year
      (i64.div_u
        (i64.sub
          (i64.add
            (i64.sub (local.get $day) (i64.div_u (local.get $day) (i64.const 1460)))
            (i64.div_u (local.get $day) (i64.const 36524)))
          (i64.div_u (local.get $day) (i64.const 146096)))
        (i64.const 365)))
    (local.set $day
      (i64.sub
        (local.get $day)
        (i64.sub
          (i64.add
            (i64.mul (local.get $year) (i64.const 365)) (i64.div_u (local.get $year) (i64.const 4)))
          (i64.div_u (local.get $year) (i64.const 100)))))
    ;; The month from March, 0 to 11.
    (local.set $month
      (i64.div_u
        (i64.add (i64.mul (local.get $day) (i64.const 5)) (i64.const 2)) (i64.const 153)))
    (local.set $day
      (i64.add
        (i64.sub
          (local.get $day)
          (i64.div_u
            (i64.add (i64.mul (local.get $month) (i64.const 153)) (i64.const 2)) (i64.const 5)))
        (i64.const 1)))
    (local.set $month
      (i64.add
        (local.get $month)
        (select (i64.const 3) (i64.const -9) (i64.lt_u (local.get $month) (i64.const 10)))))
    (local.set $year
      (i64.add
        (i64.add (local.get $year) (i64.mul (local.get $era) (i64.const 400)))
        (i64.extend_i32_u (i64.le_u (local.get $month) (i64.const 2)))))

    (if (i64.lt_s (local.get $year) (i64.const 0))
      (then
        (call $append_byte (local.get $buffer) (i32.const 45))
        (local.set $year (i64.sub (i64.const 0) (local.get $year)))))
    (call $append_padded (local.get $buffer) (local.get $year) (i32.const 4))
    (call $append_byte (local.get $buffer) (i32.const 45))
    (call $append_padded (local.get $buffer) (local.get $month) (i32.const 2))
    (call $append_byte (local.get $buffer) (i32.const 45))
    (call $append_padded (local.get $buffer) (local.get $day) (i32.const 2))
    (call $append_byte (local.get $buffer) (i32.const 32))
    (call $append_padded
      (local.get $buffer) (i64.div_u (local.get $second) (i64.const 3600)) (i32.const 2))
    (call $append_byte (local.get $buffer) (i32.const 58))
    (call $append_padded
      (local.get $buffer)
      (i64.rem_u (i64.div_u (local.get $second) (i64.const 60)) (i64.const 60))
      (i32.const 2))
    (call $append_byte (local.get $buffer) (i32.const 58))
    (call $append_padded
      (local.get $buffer) (i64.rem_u (local.get $second) (i64.const 60)) (i32.const 2))
    (call $text_of (local.get $buffer)))

  ;; The lowest nine bits of a FileMode: rwx for owner, group and others.
  (func $file_mode_text (param $bits i64) (result (ref $string))
    (local $text (ref $string)) (local $index i32)
    ;; Filled with `-`.
    (local.set $text (array.new $string (i32.const 45) (i32.const 9)))
    (loop $next
      (if (i64.ne
            (i64.and
              (i64.shr_u (local.get $bits) (i64.extend_i32_u (i32.sub (i32.const 8) (local.get $index))))
              (i64.const 1))
            (i64.const 0))
        (then
          (array.set $string (local.get $text) (local.get $index)
            ;; r, w or x
            (select
              (select
                (i32.const 119)
                (i32.const 120)
                (i32.eq (i32.rem_u (local.get $index) (i32.const 3)) (i32.const 1)))
              (i32.const 114)
              (i32.rem_u (local.get $index) (i32.const 3))))))
      (local.set $index (i32.add (local.get $index) (i32.const 1)))
      (br_if $next (i32.lt_u (local.get $index) (i32.const 9))))
    (local.get $text))

  ;; An object that is printed in a way of its own; null for every other one.
  (func $special_text (param $object (ref $object)) (result (ref null $string))
    (local $buffer (ref $buffer))
    (block $other
      (block $opaque
      (block $markdown
        (block $file_mode
          (block $date_time
            (block $time_span
              (block $size
                (br_table $other $other $other $size $time_span $date_time $file_mode $markdown $opaque $other
                  (struct.get $descriptor $kind
                    (struct.get $object $descriptor (local.get $object)))))
              (return (call $size_text (call $number_in (local.get $object) (i32.const 0)))))
            (return (call $time_span_text (call $number_in (local.get $object) (i32.const 0)))))
          ;; Its field `epoch`.
          (return (call $date_time_text (call $read_epoch (call $number_in (local.get $object) (i32.const 6))))))
        (return (call $file_mode_text (call $number_in (local.get $object) (i32.const 0)))))
      (return
        (ref.cast (ref $string)
          (array.get $values (call $fields_of (local.get $object)) (i32.const 0)))))
      (local.set $buffer (call $new_buffer))
      (call $append_byte (local.get $buffer) (i32.const 60)) ;; <
      (call $append_text (local.get $buffer)
        (struct.get $descriptor $type_name (struct.get $object $descriptor (local.get $object))))
      (call $append_byte (local.get $buffer) (i32.const 62)) ;; >
      (return (call $text_of (local.get $buffer))))
    (ref.null $string))

  ;; The text of a value without parts of its own, as inside another value; null for every other value.
  (func $simple_text (param $value eqref) (result (ref null $string))
    (local $buffer (ref $string))
    (if (i32.or (ref.test (ref $box_i64) (local.get $value)) (ref.test (ref $box_signed) (local.get $value)))
      (then (return (call $signed_digits (call $integer_in (local.get $value))))))
    (if (ref.test (ref $string) (local.get $value))
      (then (return (call $quoted (ref.cast (ref $string) (local.get $value))))))
    (if (ref.test (ref $bigint) (local.get $value))
      (then (return (call $bigint_text (ref.cast (ref $bigint) (local.get $value))))))
    (if (ref.test (ref $object) (local.get $value))
      (then (return (call $special_text (ref.cast (ref $object) (local.get $value))))))
    (if (i32.or
          (ref.test (ref $box_unsigned) (local.get $value)) (ref.test (ref $box_u64) (local.get $value)))
      (then (return (call $digits (call $integer_in (local.get $value)) (i32.const 0)))))
    (if (ref.test (ref $box_bool) (local.get $value))
      (then
        (return
          (if (result (ref $string)) (struct.get $box_bool 0 (ref.cast (ref $box_bool) (local.get $value)))
            (then (global.get $t_true))
            (else (global.get $t_false))))))
    (if (ref.test (ref $unit) (local.get $value)) (then (return (global.get $t_unit))))
    (if (ref.test (ref $growing) (local.get $value)) (then (return (global.get $t_growing))))
    (local.set $buffer (array.new_default $string (i32.const 32)))
    (if (ref.test (ref $box_f32) (local.get $value))
      (then
        (return
          (call $resized
            (local.get $buffer)
            (call $format_f32
              (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $value))) (local.get $buffer))
            (i32.const 0)))))
    (if (ref.test (ref $box_f64) (local.get $value))
      (then
        (return
          (call $resized
            (local.get $buffer)
            (call $format_f64
              (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $value))) (local.get $buffer))
            (i32.const 0)))))
    (if (ref.test (ref $function) (local.get $value)) (then (return (global.get $t_function))))
    (if (ref.test (ref $lazy) (local.get $value)) (then (return (global.get $t_lazy))))
    (if (ref.test (ref $seq) (local.get $value)) (then (return (global.get $t_seq))))
    (ref.null $string))

  ;; What is still to be printed, one after the other. This is the stack of $to_text: nothing here may
  ;; recurse, as values can be nested deeper than calls.
  (type $task (struct
    (field $value eqref)
    ;; 0  a value, as inside another one
    ;; 1  a $string to be written as it is
    ;; 2  the elements of a list that follow others, and its end
    ;; 3  all elements of a list, and its end
    ;; 4  a `$ref` whose content was printed
    (field $mode i32)
    (field $next (ref null $task))))
  (func $write_later (param $text (ref $string)) (param $next (ref null $task)) (result (ref $task))
    (struct.new $task (local.get $text) (i32.const 1) (local.get $next)))

  ;; Begins to print an object: writes to $buffer what comes before its fields. Result: the tasks for the rest
  ;; of it, followed by $tasks.
  (func $begin_object
    (param $buffer (ref $buffer)) (param $object (ref $object)) (param $tasks (ref null $task))
    (result (ref null $task))
    (local $descriptor (ref $descriptor)) (local $fields (ref $values)) (local $index i32)
    (local $kind i32) (local $separator (ref $string))
    (local.set $descriptor (struct.get $object $descriptor (local.get $object)))
    (local.set $kind (struct.get $descriptor $kind (local.get $descriptor)))
    (local.set $fields (call $fields_of (local.get $object)))
    (local.set $index (array.len (local.get $fields)))
    ;; Case
    (if (i32.eq (local.get $kind) (i32.const 2))
      (then
        (call $append_text (local.get $buffer) (struct.get $descriptor $case_name (local.get $descriptor)))
        (if (i32.eqz (local.get $index)) (then (return (local.get $tasks))))
        (call $append_text (local.get $buffer) (global.get $t_space))
        (if (i32.eq (local.get $index) (i32.const 1))
          (then
            (return
              (struct.new $task
                (array.get $values (local.get $fields) (i32.const 0)) (i32.const 0) (local.get $tasks)))))))
    (local.set $separator (global.get $t_comma))
    ;; Record
    (if (i32.eq (local.get $kind) (i32.const 1))
      (then
        (call $append_text (local.get $buffer) (global.get $t_open_record))
        (local.set $separator (global.get $t_semicolon))
        (local.set $tasks
          (call $write_later
            ;; `{ }` has only one space.
            (if (result (ref $string)) (local.get $index)
              (then (global.get $t_close_record))
              (else (global.get $t_close_brace)))
            (local.get $tasks))))
      (else
        (call $append_text (local.get $buffer) (global.get $t_open))
        (local.set $tasks (call $write_later (global.get $t_close) (local.get $tasks)))))
    ;; The last field is put on the stack first.
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $index)))
        (local.set $index (i32.sub (local.get $index) (i32.const 1)))
        (local.set $tasks
          (struct.new $task
            (array.get $values (local.get $fields) (local.get $index)) (i32.const 0) (local.get $tasks)))
        (if (i32.eq (local.get $kind) (i32.const 1))
          (then
            (local.set $tasks (call $write_later (global.get $t_equals) (local.get $tasks)))
            (local.set $tasks
              (call $write_later
                (array.get $strings
                  (struct.get $descriptor $field_names (local.get $descriptor)) (local.get $index))
                (local.get $tasks)))))
        (if (local.get $index)
          (then (local.set $tasks (call $write_later (local.get $separator) (local.get $tasks)))))
        (br $next)))
    (local.get $tasks))

  ;; How often `to_text` was called for a value with parts. A ref is marked with it instead of a flag, which
  ;; would stay set if Ctrl-C ends the printing.
  (global $prints (mut i32) (i32.const 0))

  ;; The built-in toText: any value as text, a string as it is.
  (func $to_text (export "to_text") (param $value eqref) (result (ref $string))
    (local $simple (ref null $string)) (local $buffer (ref $buffer)) (local $mode i32)
    (local $tasks (ref null $task)) (local $cell (ref $cell)) (local $ref (ref $ref))
    (if (ref.test (ref $string) (local.get $value))
      (then (return (ref.cast (ref $string) (local.get $value)))))
    (local.set $simple (call $simple_text (local.get $value)))
    (if (i32.eqz (ref.is_null (local.get $simple)))
      (then (return (ref.as_non_null (local.get $simple)))))
    (local.set $buffer (call $new_buffer))
    (global.set $prints (i32.add (global.get $prints) (i32.const 1)))
    (loop $next
      (call $count)
      (block $done
        (if (i32.eq (local.get $mode) (i32.const 4))
          (then
            (struct.set $ref $printed_by (ref.cast (ref $ref) (local.get $value)) (i32.const 0))
            (br $done)))
        ;; The elements of a list.
        (if (i32.ge_u (local.get $mode) (i32.const 2))
          (then
            (if (ref.is_null (local.get $value))
              (then
                (call $append_text (local.get $buffer) (global.get $t_close_list))
                (br $done)))
            (local.set $cell (ref.cast (ref $cell) (local.get $value)))
            (if (i32.eq (local.get $mode) (i32.const 2))
              (then (call $append_text (local.get $buffer) (global.get $t_semicolon))))
            (local.set $simple (call $simple_text (struct.get $cell $head (local.get $cell))))
            (if (ref.is_null (local.get $simple))
              (then
                (local.set $tasks
                  (struct.new $task
                    (struct.get $cell $tail (local.get $cell)) (i32.const 2) (local.get $tasks)))
                (local.set $value (struct.get $cell $head (local.get $cell)))
                (local.set $mode (i32.const 0)))
              (else
                (call $append_text (local.get $buffer) (ref.as_non_null (local.get $simple)))
                (local.set $value (struct.get $cell $tail (local.get $cell)))
                (local.set $mode (i32.const 2))))
            (br $next)))
        (if (i32.eq (local.get $mode) (i32.const 1))
          (then
            (call $append_text (local.get $buffer) (ref.cast (ref $string) (local.get $value)))
            (br $done)))
        ;; A value.
        (if (ref.is_null (local.get $value))
          (then
            (call $append_text (local.get $buffer) (global.get $t_empty_list))
            (br $done)))
        (if (ref.test (ref $cell) (local.get $value))
          (then
            (call $append_text (local.get $buffer) (global.get $t_open_list))
            (local.set $mode (i32.const 3))
            (br $next)))
        (local.set $simple (call $simple_text (local.get $value)))
        (if (i32.eqz (ref.is_null (local.get $simple)))
          (then
            (call $append_text (local.get $buffer) (ref.as_non_null (local.get $simple)))
            (br $done)))
        (if (ref.test (ref $ref) (local.get $value))
          (then
            (local.set $ref (ref.cast (ref $ref) (local.get $value)))
            (if (i32.eq (struct.get $ref $printed_by (local.get $ref)) (global.get $prints))
              (then
                (call $append_text (local.get $buffer) (global.get $t_open_ref))
                (br $done)))
            (call $append_text (local.get $buffer) (global.get $t_ref))
            (struct.set $ref $printed_by (local.get $ref) (global.get $prints))
            (local.set $tasks
              (struct.new $task (local.get $ref) (i32.const 4) (local.get $tasks)))
            (local.set $value (struct.get $ref $content (local.get $ref)))
            (br $next)))
        ;; This traps for a value of a kind that nobody has taught this module to print.
        (local.set $tasks
          (call $begin_object
            (local.get $buffer) (ref.cast (ref $object) (local.get $value)) (local.get $tasks))))
      (if (ref.is_null (local.get $tasks)) (then (return (call $text_of (local.get $buffer)))))
      (local.set $value (struct.get $task $value (local.get $tasks)))
      (local.set $mode (struct.get $task $mode (local.get $tasks)))
      (local.set $tasks (struct.get $task $next (local.get $tasks)))
      (br $next))
    (unreachable))

  ;; ---- Values shown by a debugger

  ;; It calls these while the program is paused, so nothing here runs code of the program or changes anything
  ;; that the program can see. A value can be large: the debugger puts its parts together itself, and stops
  ;; when it has enough.

  ;; Surround a call of code without effects, however that ends: also by a trap, which skips the ends of its
  ;; cleanups. The program finds everything here as it was, and the code runs as at the start of a program.
  (func (export "begin_look")
    (global.set $kept_countdown (global.get $countdown))
    (global.set $kept_cleaning (global.get $cleaning))
    (global.set $kept_stop_later (global.get $stop_later))
    (global.set $kept_cleanup_started (global.get $cleanup_started))
    (global.set $countdown (global.get $interval))
    (global.set $cleaning (i32.const 0))
    (global.set $stop_later (i32.const 0))
    (global.set $cleanup_started (i32.const 0))
    (global.set $looking (i32.const 1)))
  (func (export "end_look")
    (global.set $countdown (global.get $kept_countdown))
    (global.set $cleaning (global.get $kept_cleaning))
    (global.set $stop_later (global.get $kept_stop_later))
    (global.set $cleanup_started (global.get $kept_cleanup_started))
    (global.set $looking (i32.const 0)))

  ;; What a value is, a DebuggedKind.
  (func (export "debugged_kind") (param $value eqref) (result i32)
    (if (ref.is_null (local.get $value)) (then (return (i32.const 0))))
    (if (ref.test (ref $cell) (local.get $value)) (then (return (i32.const 1))))
    (if (ref.test (ref $string) (local.get $value)) (then (return (i32.const 2))))
    (if (ref.test (ref $ref) (local.get $value)) (then (return (i32.const 3))))
    (if (ref.test (ref $object) (local.get $value)) (then (return (i32.const 4))))
    (i32.const 5))
  ;; The text of a value that has one without its parts, a string in quotes; else null.
  (func (export "debugged_text") (param $value eqref) (result (ref null $string))
    (call $simple_text (local.get $value)))
  ;; The fields of an object, numbers in their boxes.
  (func (export "debugged_fields") (param $value eqref) (result (ref $values))
    (call $fields_of (ref.cast (ref $object) (local.get $value))))

  ;; ---- Values shown by the prompt

  ;; Shows any value as text: as println, but a string in quotes.
  (func $show (export "show") (param $value eqref)
    (call $show_text (call $shown_text (local.get $value))))
  ;; The text of a value that the prompt shows. $for_reader is 0 again also if Ctrl-C ends the making of it.
  (func $shown_text (param $value eqref) (result (ref $string))
    (local $exception exnref) (local $text (ref null $string))
    (if (ref.test (ref $string) (local.get $value))
      (then (return (call $quoted (ref.cast (ref $string) (local.get $value))))))
    (local.set $exception
      (block $failed (result exnref)
        (try_table (catch_all_ref $failed)
          (global.set $for_reader (i32.const 1))
          (local.set $text (call $to_text (local.get $value)))
          (global.set $for_reader (i32.const 0))
          (return (ref.as_non_null (local.get $text))))
        (unreachable)))
    (global.set $for_reader (i32.const 0))
    (throw_ref (local.get $exception)))
  ;; The same for the cells of a table, see $table_cells.
  (func $shown_cells (param $list (ref null $cell)) (param $columns i32) (result (ref $arguments))
    (local $exception exnref) (local $cells (ref null $arguments))
    (local.set $exception
      (block $failed (result exnref)
        (try_table (catch_all_ref $failed)
          (global.set $for_reader (i32.const 1))
          (local.set $cells (call $table_cells (local.get $list) (local.get $columns)))
          (global.set $for_reader (i32.const 0))
          (return (ref.as_non_null (local.get $cells))))
        (unreachable)))
    (global.set $for_reader (i32.const 0))
    (throw_ref (local.get $exception)))
  ;; The epoch whose calendar a DateTime of $epoch is printed with.
  (func $read_epoch (param $epoch i64) (result i64)
    (if (global.get $for_reader)
      (then (return (i64.add (local.get $epoch) (call $zone_offset (local.get $epoch))))))
    (local.get $epoch))
  ;; A value as a cell of a table.
  (func $cell_text (param $value eqref) (result (ref $string))
    (if (ref.test (ref $box_f64) (local.get $value))
      (then (return (ref.cast (ref $string)
        (call $format_cell (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $value))))))))
    (if (ref.test (ref $box_f32) (local.get $value))
      (then (return (ref.cast (ref $string)
        (call $format_cell
          (f64.promote_f32 (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $value)))))))))
    (call $to_text (local.get $value)))
  ;; The cells of a table, row by row: the first $columns fields of each object in $list.
  (func $table_cells (param $list (ref null $cell)) (param $columns i32) (result (ref $arguments))
    (local $cells (ref $arguments)) (local $cell (ref null $cell)) (local $next i32)
    (local $fields (ref $values)) (local $column i32)
    (local.set $cell (local.get $list))
    (block $counted
      (loop $row
        (br_if $counted (ref.is_null (local.get $cell)))
        (call $count)
        (local.set $next (i32.add (local.get $next) (local.get $columns)))
        (local.set $cell (struct.get $cell $tail (local.get $cell)))
        (br $row)))
    (local.set $cells (array.new_default $arguments (local.get $next)))
    (local.set $next (i32.const 0))
    (local.set $cell (local.get $list))
    (block $done
      (loop $row
        (br_if $done (ref.is_null (local.get $cell)))
        (local.set $fields
          (call $fields_of (ref.cast (ref $object) (struct.get $cell $head (local.get $cell)))))
        (local.set $column (i32.const 0))
        (loop $field
          (call $count)
          (array.set $arguments (local.get $cells) (local.get $next)
            (call $cell_text (array.get $values (local.get $fields) (local.get $column))))
          (local.set $next (i32.add (local.get $next) (i32.const 1)))
          (local.set $column (i32.add (local.get $column) (i32.const 1)))
          (br_if $field (i32.lt_u (local.get $column) (local.get $columns))))
        (local.set $cell (struct.get $cell $tail (local.get $cell)))
        (br $row)))
    (local.get $cells))

  ;; Shows a list of objects as a table, or as text if nobody shows tables.
  (func (export "show_table")
    (param $list (ref null $cell)) (param $module i32) (param $table i32) (param $columns i32) (param $has_files i32)
    (local $phase i32)
    (if (i32.eqz (call $shows_tables))
      (then
        (call $show (local.get $list))
        (return)))
    (local.set $phase (call $phase))
    (call $obey
      (call $host_show_table
        (local.get $module) (local.get $table)
        (call $shown_cells (local.get $list) (local.get $columns))
        (select (result (ref null $cell)) (local.get $list) (ref.null $cell) (local.get $has_files))
        (local.get $phase))
      (local.get $phase)))

  ;; The built-in println: writes any value as text, and a line end, to standard output, in one go.
  (func (export "println") (param $value eqref)
    (call $write_line (i32.const 0) (local.get $value)))
  ;; The built-in print: the same without the line end.
  (func (export "print") (param $value eqref)
    (call $write (i32.const 0) (call $to_text (local.get $value))))
  ;; As println, to a Stream.
  (func $write_line (param $stream i32) (param $value eqref)
    (call $write (local.get $stream) (call $line_of (local.get $value))))
  ;; Any value as text, and a line end.
  (func $line_of (param $value eqref) (result (ref $string))
    (local $text (ref $string)) (local $length i32)
    (local.set $text (call $to_text (local.get $value)))
    (local.set $length (array.len (local.get $text)))
    (local.set $text (call $resized (local.get $text) (local.get $length) (i32.const 1)))
    (array.set $string (local.get $text) (local.get $length) (i32.const 10))
    (local.get $text))

  ;; ---- Lists

  ;; The built-in length: how many elements $list has.
  ;; Buffers. One that a function changes comes in a `ref`, as each argument with `mut`.
  (func $growing_in (param $ref (ref $ref)) (result (ref $growing))
    (ref.cast (ref $growing) (struct.get $ref $content (local.get $ref))))
  ;; $length empty places, or the end of the program if there cannot be so many.
  (func $new_slots (param $length i64) (result (ref $slots))
    (array.new_default $slots
      (select
        (i32.wrap_i64 (local.get $length))
        (i32.const -1)
        (i64.le_u (local.get $length) (i64.const 0xffffffff)))))
  (func (export "buffer_make") (param $count i64) (param $value eqref) (result (ref $growing))
    (local $items (ref $slots))
    (if (i64.lt_s (local.get $count) (i64.const 0)) (then (local.set $count (i64.const 0))))
    (local.set $items (call $new_slots (local.get $count)))
    (array.fill $slots
      (local.get $items) (i32.const 0) (local.get $value) (i32.wrap_i64 (local.get $count)))
    (struct.new $growing (local.get $items) (i32.wrap_i64 (local.get $count))))
  (func $buffer_add (param $buffer (ref $growing)) (param $value eqref)
    (local $count i32) (local $larger (ref $slots))
    (local.set $count (struct.get $growing $count (local.get $buffer)))
    (if (i32.eq (local.get $count) (array.len (struct.get $growing $items (local.get $buffer))))
      (then
        (local.set $larger
          (call $new_slots
            (i64.add (i64.mul (i64.extend_i32_u (local.get $count)) (i64.const 2)) (i64.const 8))))
        (array.copy $slots $slots
          (local.get $larger) (i32.const 0)
          (struct.get $growing $items (local.get $buffer)) (i32.const 0) (local.get $count))
        (struct.set $growing $items (local.get $buffer) (local.get $larger))))
    (array.set $slots
      (struct.get $growing $items (local.get $buffer)) (local.get $count) (local.get $value))
    (struct.set $growing $count (local.get $buffer) (i32.add (local.get $count) (i32.const 1))))
  (func (export "buffer_append") (param $ref (ref $ref)) (param $value eqref)
    (call $buffer_add (call $growing_in (local.get $ref)) (local.get $value)))
  (func (export "buffer_of_list") (param $list (ref null $cell)) (result (ref $growing))
    (local $buffer (ref $growing))
    (local.set $buffer (struct.new $growing (call $new_slots (i64.const 8)) (i32.const 0)))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (call $buffer_add (local.get $buffer) (struct.get $cell $head (local.get $list)))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (local.get $buffer))
  (func (export "buffer_to_list") (param $buffer (ref $growing)) (result (ref null $cell))
    (local $index i32) (local $list (ref null $cell))
    (local.set $index (struct.get $growing $count (local.get $buffer)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $index)))
        (call $count)
        (local.set $index (i32.sub (local.get $index) (i32.const 1)))
        (local.set $list
          (struct.new $cell
            (array.get $slots (struct.get $growing $items (local.get $buffer)) (local.get $index))
            (local.get $list)))
        (br $next)))
    (local.get $list))
  (func (export "buffer_length") (param $buffer (ref $growing)) (result i64)
    (i64.extend_i32_u (struct.get $growing $count (local.get $buffer))))
  (func (export "buffer_item_at") (param $buffer (ref $growing)) (param $index i64) (result eqref)
    (array.get $slots (struct.get $growing $items (local.get $buffer)) (i32.wrap_i64 (local.get $index))))
  (func (export "buffer_put_at") (param $ref (ref $ref)) (param $index i64) (param $value eqref)
    (array.set $slots
      (struct.get $growing $items (call $growing_in (local.get $ref)))
      (i32.wrap_i64 (local.get $index)) (local.get $value)))
  (func (export "buffer_shorten") (param $ref (ref $ref))
    (local $buffer (ref $growing)) (local $last i32)
    (local.set $buffer (call $growing_in (local.get $ref)))
    (local.set $last (i32.sub (struct.get $growing $count (local.get $buffer)) (i32.const 1)))
    ;; Nothing else would free the element.
    (array.set $slots (struct.get $growing $items (local.get $buffer)) (local.get $last) (ref.null eq))
    (struct.set $growing $count (local.get $buffer) (local.get $last)))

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

  ;; The built-in range for unlimited integers: from $first to $last, both included.
  (func (export "range_bigint") (param $first (ref $bigint)) (param $last (ref $bigint)) (result (ref null $cell))
    (local $list (ref null $cell)) (local $one (ref $bigint))
    (if (i32.gt_s (call $compare_bigints (local.get $first) (local.get $last)) (i32.const 0))
      (then (return (local.get $list))))
    (local.set $one (call $bigint_from_i64 (i64.const 1)))
    ;; From the last number to the first, as a list grows at its front.
    (loop $next
      (call $count)
      (local.set $list (struct.new $cell (local.get $last) (local.get $list)))
      (if (call $compare_bigints (local.get $first) (local.get $last))
        (then
          (local.set $last (call $bigint_sub (local.get $last) (local.get $one)))
          (br $next))))
    (local.get $list))

  ;; How many steps rangeStep makes after $first, which count for whole numbers of 64 bits, signed if $signed
  ;; is 1. The second result is 1 if the list is empty.
  (func (export "count_steps")
    (param $first i64) (param $distance i64) (param $last i64) (param $signed i32) (result i64 i32)
    (local $lower i64) (local $upper i64)
    (local.set $lower (local.get $first))
    (local.set $upper (local.get $last))
    (if (i32.and (local.get $signed) (i64.lt_s (local.get $distance) (i64.const 0)))
      (then
        (local.set $lower (local.get $last))
        (local.set $upper (local.get $first))
        ;; The smallest number stays as it is, which is right as an unsigned one.
        (local.set $distance (i64.sub (i64.const 0) (local.get $distance)))))
    (if (i32.or
          (i64.eqz (local.get $distance))
          (if (result i32) (local.get $signed)
            (then (i64.gt_s (local.get $lower) (local.get $upper)))
            (else (i64.gt_u (local.get $lower) (local.get $upper)))))
      (then (return (i64.const 0) (i32.const 1))))
    (i64.div_u (i64.sub (local.get $upper) (local.get $lower)) (local.get $distance))
    (i32.const 0))

  ;; The sum of whole numbers of a fixed size, signed if $signed is 1, and 1 if it does not fit into 64 bits.
  ;; It is computed in 128 bits, so only the whole sum counts.
  (func (export "sum_integers") (param $list (ref null $cell)) (param $signed i32) (result i64 i32)
    (local $low i64) (local $high i64) (local $value i64)
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (local.set $value (call $integer_in (struct.get $cell $head (local.get $list))))
        (local.set $low (i64.add (local.get $low) (local.get $value)))
        (local.set $high
          (i64.add
            (i64.add
              (local.get $high)
              (i64.extend_i32_u (i64.lt_u (local.get $low) (local.get $value))))
            (select
              (i64.shr_s (local.get $value) (i64.const 63)) (i64.const 0) (local.get $signed))))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (local.get $low)
    (i64.ne
      (local.get $high)
      (select (i64.shr_s (local.get $low) (i64.const 63)) (i64.const 0) (local.get $signed))))
  (func (export "sum_f32") (param $list (ref null $cell)) (result f32)
    (local $sum f32)
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (local.set $sum
          (f32.add
            (local.get $sum)
            (struct.get $box_f32 0 (ref.cast (ref $box_f32) (struct.get $cell $head (local.get $list))))))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (local.get $sum))
  (func (export "sum_f64") (param $list (ref null $cell)) (result f64)
    (local $sum f64)
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (local.set $sum
          (f64.add
            (local.get $sum)
            (struct.get $box_f64 0 (ref.cast (ref $box_f64) (struct.get $cell $head (local.get $list))))))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (local.get $sum))
  (func (export "sum_bigint") (param $list (ref null $cell)) (result (ref $bigint))
    (local $sum (ref $bigint))
    (local.set $sum (call $bigint_from_i64 (i64.const 0)))
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (local.set $sum
          (call $bigint_add
            (local.get $sum) (ref.cast (ref $bigint) (struct.get $cell $head (local.get $list)))))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (local.get $sum))

  ;; ---- Functions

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

  ;; ---- Comparing any values
  ;;
  ;; There is no shortcut for the same object twice: nan inside makes a value unequal to itself.

  ;; Whether two values of one type without parts of their own are equal: 1 or 0; 2 if they have parts.
  (func $equal_simple (param $left eqref) (param $right eqref) (result i32)
    (if (i32.or
          (i32.or
            (ref.test (ref $box_i64) (local.get $left)) (ref.test (ref $box_signed) (local.get $left)))
          (i32.or
            (ref.test (ref $box_u64) (local.get $left)) (ref.test (ref $box_unsigned) (local.get $left))))
      (then
        (return
          (i64.eq (call $integer_in (local.get $left)) (call $integer_in (local.get $right))))))
    (if (ref.test (ref $string) (local.get $left))
      (then
        (return
          (call $equal_strings
            (ref.cast (ref $string) (local.get $left)) (ref.cast (ref $string) (local.get $right))))))
    (if (ref.test (ref $box_f64) (local.get $left))
      (then
        (return
          (f64.eq
            (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $left)))
            (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $right)))))))
    (if (ref.test (ref $box_f32) (local.get $left))
      (then
        (return
          (f32.eq
            (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $left)))
            (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $right)))))))
    (if (ref.test (ref $box_bool) (local.get $left))
      (then
        (return
          (i32.eq
            (struct.get $box_bool 0 (ref.cast (ref $box_bool) (local.get $left)))
            (struct.get $box_bool 0 (ref.cast (ref $box_bool) (local.get $right)))))))
    (if (ref.test (ref $bigint) (local.get $left))
      (then
        (return
          (i32.eqz
            (call $compare_bigints
              (ref.cast (ref $bigint) (local.get $left)) (ref.cast (ref $bigint) (local.get $right)))))))
    (select (i32.const 1) (i32.const 2) (ref.test (ref $unit) (local.get $left))))

  ;; Two values still to be compared. This is the stack of `equal_values`, which may not recurse either.
  (type $pair (struct
    (field $left eqref)
    (field $right eqref)
    (field $next (ref null $pair))))

  ;; Whether two values of one type are equal: 1 or 0.
  (func $equal_values (export "equal_values") (param $left eqref) (param $right eqref) (result i32)
    (local $equal i32) (local $pairs (ref null $pair)) (local $index i32)
    (local $left_fields (ref $values)) (local $right_fields (ref $values))
    (loop $next
      (block $done
        (local.set $equal (call $equal_simple (local.get $left) (local.get $right)))
        (if (i32.eqz (local.get $equal)) (then (return (i32.const 0))))
        (br_if $done (i32.eq (local.get $equal) (i32.const 1)))
        (call $count)
        ;; Lists.
        (if (i32.or (ref.is_null (local.get $left)) (ref.is_null (local.get $right)))
          (then
            (br_if $done (i32.and (ref.is_null (local.get $left)) (ref.is_null (local.get $right))))
            (return (i32.const 0))))
        (if (ref.test (ref $cell) (local.get $left))
          (then
            (local.set $pairs
              (struct.new $pair
                (struct.get $cell $tail (ref.cast (ref $cell) (local.get $left)))
                (struct.get $cell $tail (ref.cast (ref $cell) (local.get $right)))
                (local.get $pairs)))
            (local.set $left (struct.get $cell $head (ref.cast (ref $cell) (local.get $left))))
            (local.set $right (struct.get $cell $head (ref.cast (ref $cell) (local.get $right))))
            (br $next)))
        ;; Objects. This traps for a value of a kind that nobody has taught this module to compare.
        (if (i32.ne
              (call $case_number (ref.cast (ref $object) (local.get $left)))
              (call $case_number (ref.cast (ref $object) (local.get $right))))
          (then (return (i32.const 0))))
        (local.set $left_fields (call $fields_of (ref.cast (ref $object) (local.get $left))))
        (local.set $right_fields (call $fields_of (ref.cast (ref $object) (local.get $right))))
        (local.set $index (array.len (local.get $left_fields)))
        (loop $field
          (if (local.get $index)
            (then
              (local.set $index (i32.sub (local.get $index) (i32.const 1)))
              (local.set $pairs
                (struct.new $pair
                  (array.get $values (local.get $left_fields) (local.get $index))
                  (array.get $values (local.get $right_fields) (local.get $index))
                  (local.get $pairs)))
              (br $field)))))
      (if (ref.is_null (local.get $pairs)) (then (return (i32.const 1))))
      (local.set $left (struct.get $pair $left (local.get $pairs)))
      (local.set $right (struct.get $pair $right (local.get $pairs)))
      (local.set $pairs (struct.get $pair $next (local.get $pairs)))
      (br $next))
    (unreachable))
  (func $case_number (param $object (ref $object)) (result i32)
    (struct.get $descriptor $case_number (struct.get $object $descriptor (local.get $object))))

  ;; How two values of one ordered type compare: 1 less, 2 equal, 4 greater, 0 none of them, as with nan.
  (func (export "order_values") (param $left eqref) (param $right eqref) (result i32)
    (local $field i32) (local $difference i32)
    (if (ref.test (ref $string) (local.get $left))
      (then
        (local.set $difference
          (call $compare_strings
            (ref.cast (ref $string) (local.get $left)) (ref.cast (ref $string) (local.get $right))))
        (return
          (call $order_bits
            (i32.lt_s (local.get $difference) (i32.const 0))
            (i32.eqz (local.get $difference))
            (i32.gt_s (local.get $difference) (i32.const 0))))))
    (if (ref.test (ref $bigint) (local.get $left))
      (then
        (return
          (call $order_signed
            (i64.extend_i32_s
              (call $compare_bigints
                (ref.cast (ref $bigint) (local.get $left)) (ref.cast (ref $bigint) (local.get $right))))
            (i64.const 0)))))
    (if (ref.test (ref $object) (local.get $left))
      (then
        ;; A DateTime goes by its field `epoch`, a Size and a TimeSpan by their only one.
        (local.set $field
          (select (i32.const 6) (i32.const 0)
            (i32.eq
              (struct.get $descriptor $kind
                (struct.get $object $descriptor (ref.cast (ref $object) (local.get $left))))
              (i32.const 5))))
        (return
          (call $order_signed
            (call $number_in (ref.cast (ref $object) (local.get $left)) (local.get $field))
            (call $number_in (ref.cast (ref $object) (local.get $right)) (local.get $field))))))
    (if (ref.test (ref $box_f64) (local.get $left))
      (then
        (return
          (call $order_floats
            (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $left)))
            (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $right)))))))
    (if (ref.test (ref $box_f32) (local.get $left))
      (then
        (return
          (call $order_floats
            (f64.promote_f32 (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $left))))
            (f64.promote_f32 (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $right))))))))
    (if (ref.test (ref $box_u64) (local.get $left))
      (then
        ;; With the highest bit turned, unsigned numbers are in the order of signed ones.
        (return
          (call $order_signed
            (i64.xor (call $integer_in (local.get $left)) (i64.const 0x8000000000000000))
            (i64.xor (call $integer_in (local.get $right)) (i64.const 0x8000000000000000))))))
    ;; Here is the place for `bigint`.
    (call $order_signed (call $integer_in (local.get $left)) (call $integer_in (local.get $right))))
  (func $order_bits (param $less i32) (param $equal i32) (param $greater i32) (result i32)
    (i32.or
      (local.get $less)
      (i32.or
        (i32.shl (local.get $equal) (i32.const 1)) (i32.shl (local.get $greater) (i32.const 2)))))
  (func $order_signed (param $left i64) (param $right i64) (result i32)
    (call $order_bits
      (i64.lt_s (local.get $left) (local.get $right))
      (i64.eq (local.get $left) (local.get $right))
      (i64.gt_s (local.get $left) (local.get $right))))
  (func $order_floats (param $left f64) (param $right f64) (result i32)
    (call $order_bits
      (f64.lt (local.get $left) (local.get $right))
      (f64.eq (local.get $left) (local.get $right))
      (f64.gt (local.get $left) (local.get $right))))

  ;; The built-in force: the value of $lazy, which is computed the first time. If that ends with an exception,
  ;; the next call tries again. A body that needs the value it computes is a failed check.
  (func (export "force") (param $lazy (ref $lazy)) (result eqref)
    (local $body (ref $function)) (local $exception exnref)
    (block $known
      (local.set $body (br_on_null $known (struct.get $lazy $body (local.get $lazy))))
      ;; Whoever only looks leaves it as it is: the program computes it itself, and may be doing so now.
      (if (global.get $looking)
        (then
          (return
            (call_ref $code_0
              (local.get $body)
              (ref.cast (ref $code_0) (struct.get $function $code (local.get $body)))))))
      (if (i32.eq (struct.get $lazy $computed_in (local.get $lazy)) (global.get $era))
        ;; RuntimeCheck LazyNeedsItself
        (then (throw $failure (i32.const -1) (i32.const 0))))
      (struct.set $lazy $computed_in (local.get $lazy) (global.get $era))
      (local.set $exception
        (block $failed (result exnref)
          (try_table (catch_all_ref $failed)
            (struct.set $lazy $value (local.get $lazy)
              (call_ref $code_0
                (local.get $body)
                (ref.cast (ref $code_0) (struct.get $function $code (local.get $body))))))
          (struct.set $lazy $body (local.get $lazy) (ref.null $function))
          (br $known)))
      (struct.set $lazy $computed_in (local.get $lazy) (i32.const 0))
      (throw_ref (local.get $exception)))
    (struct.get $lazy $value (local.get $lazy)))

  ;; Begins a traversal of $seq.
  (func (export "start") (param $seq (ref $seq)) (result (ref $frame))
    (local $body (ref $function))
    (local.set $body (struct.get $seq $body (local.get $seq)))
    (ref.cast (ref $frame)
      (call_ref $code_0
        (local.get $body)
        (ref.cast (ref $code_0) (struct.get $function $code (local.get $body))))))

  ;; ---- Values from the host
  ;;
  ;; A host function cannot make boxes, cells and objects itself. So it writes down how to make them, as a text of
  ;; instructions for a machine with a stack, and `decode` carries that out. ../Values.hpp writes it.

  ;; The function that gives the fields of an object, by its layout.
  (table $unpack_by_layout (ref null $unpack)
    (elem (ref.func $unpack_empty) (ref.func $unpack_value) (ref.func $unpack_number) (ref.func $unpack_error) (ref.func $unpack_3_values) (ref.func $unpack_date_time) (ref.func $unpack_8_values) (ref.func $unpack_process)))
  (func $unpack_empty (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 0))
  (func $unpack_value (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 1
      (struct.get $object_value 1 (ref.cast (ref $object_value) (local.get $object)))))
  (func $unpack_number (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 1
      (struct.new $box_i64 (struct.get $object_number 1 (ref.cast (ref $object_number) (local.get $object))))))
  (func $unpack_error (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 2
      (struct.new $box_i64 (struct.get $object_error 1 (ref.cast (ref $object_error) (local.get $object))))
      (struct.get $object_error 2 (ref.cast (ref $object_error) (local.get $object)))))
  (func $unpack_3_values (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 3
      (struct.get $object_3_values 1 (ref.cast (ref $object_3_values) (local.get $object)))
      (struct.get $object_3_values 2 (ref.cast (ref $object_3_values) (local.get $object)))
      (struct.get $object_3_values 3 (ref.cast (ref $object_3_values) (local.get $object)))))
  (func $unpack_date_time (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 7
      (struct.new $box_i64 (struct.get $object_date_time 1 (ref.cast (ref $object_date_time) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_date_time 2 (ref.cast (ref $object_date_time) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_date_time 3 (ref.cast (ref $object_date_time) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_date_time 4 (ref.cast (ref $object_date_time) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_date_time 5 (ref.cast (ref $object_date_time) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_date_time 6 (ref.cast (ref $object_date_time) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_date_time 7 (ref.cast (ref $object_date_time) (local.get $object))))))
  (func $unpack_8_values (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 8
      (struct.get $object_8_values 1 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 2 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 3 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 4 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 5 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 6 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 7 (ref.cast (ref $object_8_values) (local.get $object)))
      (struct.get $object_8_values 8 (ref.cast (ref $object_8_values) (local.get $object)))))
  (func $unpack_process (type $unpack) (param $object (ref $object)) (result (ref $values))
    (array.new_fixed $values 6
      (struct.new $box_i64 (struct.get $object_process 1 (ref.cast (ref $object_process) (local.get $object))))
      (struct.new $box_i64 (struct.get $object_process 2 (ref.cast (ref $object_process) (local.get $object))))
      (struct.get $object_process 3 (ref.cast (ref $object_process) (local.get $object)))
      (struct.new $box_f64 (struct.get $object_process 4 (ref.cast (ref $object_process) (local.get $object))))
      (struct.get $object_process 5 (ref.cast (ref $object_process) (local.get $object)))
      (struct.get $object_process 6 (ref.cast (ref $object_process) (local.get $object)))))

  ;; The descriptors of the types that host functions make values of, by numbers that the host chooses.
  (type $descriptors (array (mut (ref null $descriptor))))
  (global $descriptors (ref $descriptors) (array.new_default $descriptors (i32.const 32)))

  ;; The word of $text that starts at $start: up to a space or the end.
  (func $word (param $text (ref $string)) (param $start i32) (result (ref $string))
    (local $end i32) (local $word (ref $string))
    (local.set $end (local.get $start))
    (block $found
      (loop $next
        (br_if $found (i32.ge_u (local.get $end) (array.len (local.get $text))))
        (br_if $found
          (i32.eq (array.get_u $string (local.get $text) (local.get $end)) (i32.const 32)))
        (local.set $end (i32.add (local.get $end) (i32.const 1)))
        (br $next)))
    (local.set $word (array.new_default $string (i32.sub (local.get $end) (local.get $start))))
    (array.copy $string $string
      (local.get $word) (i32.const 0)
      (local.get $text) (local.get $start) (array.len (local.get $word)))
    (local.get $word))

  ;; Defines the descriptor $number. $names are the names of the type, of the case and of the fields, with a
  ;; space between them; a name can be empty.
  (func (export "define_descriptor")
    (param $number i32) (param $layout i32) (param $kind i32) (param $case i32) (param $fields i32)
    (param $names (ref array))
    (local $text (ref $string)) (local $type_name (ref $string)) (local $case_name (ref $string))
    (local $field_names (ref $strings)) (local $start i32) (local $index i32)
    (local.set $text (ref.cast (ref $string) (local.get $names)))
    (local.set $type_name (call $word (local.get $text) (i32.const 0)))
    (local.set $start (i32.add (array.len (local.get $type_name)) (i32.const 1)))
    (local.set $case_name (call $word (local.get $text) (local.get $start)))
    (local.set $start (i32.add (local.get $start) (array.len (local.get $case_name))))
    (local.set $field_names (array.new $strings (local.get $case_name) (local.get $fields)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (local.get $fields)))
        (local.set $start (i32.add (local.get $start) (i32.const 1)))
        (array.set $strings (local.get $field_names) (local.get $index)
          (call $word (local.get $text) (local.get $start)))
        (local.set $start
          (i32.add
            (local.get $start)
            (array.len (array.get $strings (local.get $field_names) (local.get $index)))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (array.set $descriptors (global.get $descriptors) (local.get $number)
      (struct.new $descriptor
        (local.get $kind)
        (local.get $type_name)
        (local.get $case_name)
        (local.get $case)
        (local.get $field_names)
        (ref.as_non_null (table.get $unpack_by_layout (local.get $layout))))))

  ;; The number in the $size bytes of $code from $position on, the lowest byte first.
  (func $read_number (param $code (ref $string)) (param $position i32) (param $size i32) (result i64)
    (local $value i64)
    (loop $next
      (local.set $size (i32.sub (local.get $size) (i32.const 1)))
      (local.set $value
        (i64.or
          (i64.shl (local.get $value) (i64.const 8))
          (i64.extend_i32_u
            (array.get_u $string (local.get $code) (i32.add (local.get $position) (local.get $size))))))
      (br_if $next (local.get $size)))
    (local.get $value))

  ;; Element $index of the fields that begin at $base on $stack, as a number.
  (func $number_at (param $stack (ref $arguments)) (param $base i32) (param $index i32) (result i64)
    (struct.get $box_i64 0
      (ref.cast (ref $box_i64)
        (array.get $arguments (local.get $stack) (i32.add (local.get $base) (local.get $index))))))
  (func $value_at (param $stack (ref $arguments)) (param $base i32) (param $index i32) (result eqref)
    (array.get $arguments (local.get $stack) (i32.add (local.get $base) (local.get $index))))

  ;; An object with the layout $layout and the fields that begin at $base on $stack.
  (func $new_object
    (param $layout i32) (param $descriptor (ref $descriptor)) (param $stack (ref $arguments)) (param $base i32)
    (result (ref $object))
    (block $process (block $8_values (block $date_time (block $3_values (block $error (block $number (block $value (block $empty
      (br_table $empty $value $number $error $3_values $date_time $8_values $process (local.get $layout)))
      (return (struct.new $object_empty (local.get $descriptor))))
      (return (struct.new $object_value (local.get $descriptor)
        (call $value_at (local.get $stack) (local.get $base) (i32.const 0)))))
      (return (struct.new $object_number (local.get $descriptor)
        (call $number_at (local.get $stack) (local.get $base) (i32.const 0)))))
      (return (struct.new $object_error (local.get $descriptor)
        (call $number_at (local.get $stack) (local.get $base) (i32.const 0))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 1)))))
      (return (struct.new $object_3_values (local.get $descriptor)
        (call $value_at (local.get $stack) (local.get $base) (i32.const 0))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 1))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 2)))))
      (return (struct.new $object_date_time (local.get $descriptor)
        (call $number_at (local.get $stack) (local.get $base) (i32.const 0))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 1))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 2))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 3))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 4))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 5))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 6)))))
      (return (struct.new $object_8_values (local.get $descriptor)
        (call $value_at (local.get $stack) (local.get $base) (i32.const 0))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 1))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 2))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 3))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 4))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 5))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 6))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 7)))))
    (struct.new $object_process (local.get $descriptor)
        (call $number_at (local.get $stack) (local.get $base) (i32.const 0))
        (call $number_at (local.get $stack) (local.get $base) (i32.const 1))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 2))
        (struct.get $box_f64 0 (ref.cast (ref $box_f64) (call $value_at (local.get $stack) (local.get $base) (i32.const 3))))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 4))
        (call $value_at (local.get $stack) (local.get $base) (i32.const 5))))

  ;; Carries out $code and returns what is left on its stack. Counts for Ctrl-C with every instruction:
  ;;
  ;;   0  ()               3  an i64, 8 bytes     6  the empty list
  ;;   1  true             4  an f64, 8 bytes     7  a cell of the two topmost values, the head above the tail
  ;;   2  false            5  a string: its length in 4 bytes, and its bytes
  ;;   8  an object: its layout, how many values it takes, and the number of its descriptor, a byte each
  (func $decode_all (param $code (ref $string)) (result (ref $arguments))
    (local $stack (ref $arguments)) (local $top i32) (local $position i32) (local $operation i32)
    (local $text (ref $string)) (local $value eqref)
    ;; Lists are built from their end, so the depth depends only on the type.
    (local.set $stack (array.new_default $arguments (i32.const 64)))
    (loop $next
      (if (i32.eq (local.get $position) (array.len (local.get $code)))
        (then (return (call $slice (local.get $stack) (i32.const 0) (local.get $top)))))
      (call $count)
      (local.set $operation (array.get_u $string (local.get $code) (local.get $position)))
      (local.set $position (i32.add (local.get $position) (i32.const 1)))
      (block $push
        (block $object (block $cell (block $empty (block $string (block $f64 (block $i64 (block $bool (block $unit
          (br_table $unit $bool $bool $i64 $f64 $string $empty $cell $object (local.get $operation)))
          (local.set $value (global.get $the_unit))
          (br $push))
          (local.set $value (struct.new $box_bool (i32.eq (local.get $operation) (i32.const 1))))
          (br $push))
          (local.set $value
            (struct.new $box_i64
              (call $read_number (local.get $code) (local.get $position) (i32.const 8))))
          (local.set $position (i32.add (local.get $position) (i32.const 8)))
          (br $push))
          (local.set $value
            (struct.new $box_f64
              (f64.reinterpret_i64
                (call $read_number (local.get $code) (local.get $position) (i32.const 8)))))
          (local.set $position (i32.add (local.get $position) (i32.const 8)))
          (br $push))
          (local.set $text
            (call $new_string (call $read_number (local.get $code) (local.get $position) (i32.const 4))))
          (local.set $position (i32.add (local.get $position) (i32.const 4)))
          (array.copy $string $string
            (local.get $text) (i32.const 0)
            (local.get $code) (local.get $position) (array.len (local.get $text)))
          (local.set $position (i32.add (local.get $position) (array.len (local.get $text))))
          (local.set $value (local.get $text))
          (br $push))
          (local.set $value (ref.null $cell))
          (br $push))
          (local.set $top (i32.sub (local.get $top) (i32.const 2)))
          (local.set $value
            (struct.new $cell
              (call $value_at (local.get $stack) (local.get $top) (i32.const 1))
              (ref.cast (ref null $cell)
                (call $value_at (local.get $stack) (local.get $top) (i32.const 0)))))
          (br $push))
        (local.set $top
          (i32.sub
            (local.get $top)
            (array.get_u $string (local.get $code) (i32.add (local.get $position) (i32.const 1)))))
        (local.set $value
          (call $new_object
            (array.get_u $string (local.get $code) (local.get $position))
            (ref.as_non_null
              (array.get $descriptors (global.get $descriptors)
                (array.get_u $string (local.get $code) (i32.add (local.get $position) (i32.const 2)))))
            (local.get $stack)
            (local.get $top)))
        (local.set $position (i32.add (local.get $position) (i32.const 3))))
      (array.set $arguments (local.get $stack) (local.get $top) (local.get $value))
      (local.set $top (i32.add (local.get $top) (i32.const 1)))
      (br $next))
    (unreachable))

  ;; The value that $code describes.
  (func (export "decode") (param $code (ref array)) (result eqref)
    (array.get $arguments (call $decode_all (ref.cast (ref $string) (local.get $code))) (i32.const 0)))

  ;; Calls $callee with the arguments that $code describes. For host functions that call back.
  (func $call_described (export "call_described") (param $callee (ref struct)) (param $code (ref array)) (result eqref)
    (return_call $apply_many
      (ref.cast (ref $function) (local.get $callee))
      (call $decode_all (ref.cast (ref $string) (local.get $code)))))

  ;; ---- Copies for other threads
  ;;
  ;; A store belongs to one thread, so what goes to another one becomes bytes. A value is written before its parts,
  ;; and each piece ends with a byte that says what it is. Read from the end, the parts come first, so that reading
  ;; needs only a stack of values, and neither direction calls itself, however deep a value is:
  ;;
  ;;    0  ()       3 i8, 4 i16, 5 i32, 6 u8, 7 u16, 8 u32, 11 f32: 4 bytes in front
  ;;    1  true     9 i64, 10 u64, 12 f64: 8 bytes in front
  ;;    2  false   13 a text: its bytes, and 4 bytes for its length
  ;;   14  a bigint: its digits, 4 bytes for their number, 1 if it is negative
  ;;   15  a list: 4 bytes for its length; its last element is read last
  ;;   16  an object: 2 bytes for its place in the $kinds

  (type $bytes (struct (field $text (mut (ref $string))) (field $used (mut i32))))

  ;; Makes room for $size more bytes.
  (func $reserve (param $bytes (ref $bytes)) (param $size i32)
    (local $old (ref $string)) (local $new (ref $string)) (local $needed i32)
    (local.set $old (struct.get $bytes $text (local.get $bytes)))
    (local.set $needed (i32.add (struct.get $bytes $used (local.get $bytes)) (local.get $size)))
    ;; More than an array can have.
    (if (i32.lt_s (local.get $needed) (i32.const 0)) (then (unreachable)))
    (if (i32.le_u (local.get $needed) (array.len (local.get $old))) (then (return)))
    (local.set $new
      (array.new_default $string
        (select (local.get $needed) (i32.mul (array.len (local.get $old)) (i32.const 2))
          (i32.or
            (i32.gt_u (local.get $needed) (i32.mul (array.len (local.get $old)) (i32.const 2)))
            (i32.ge_u (array.len (local.get $old)) (i32.const 0x3fffffff))))))
    (array.copy $string $string
      (local.get $new) (i32.const 0)
      (local.get $old) (i32.const 0) (struct.get $bytes $used (local.get $bytes)))
    (struct.set $bytes $text (local.get $bytes) (local.get $new)))

  ;; Adds the lowest $size bytes of a number, the lowest one first.
  (func $put (param $bytes (ref $bytes)) (param $value i64) (param $size i32)
    (local $text (ref $string)) (local $at i32)
    (call $reserve (local.get $bytes) (local.get $size))
    (local.set $text (struct.get $bytes $text (local.get $bytes)))
    (local.set $at (struct.get $bytes $used (local.get $bytes)))
    (loop $next
      (array.set $string (local.get $text) (local.get $at) (i32.wrap_i64 (local.get $value)))
      (local.set $value (i64.shr_u (local.get $value) (i64.const 8)))
      (local.set $at (i32.add (local.get $at) (i32.const 1)))
      (local.set $size (i32.sub (local.get $size) (i32.const 1)))
      (br_if $next (local.get $size)))
    (struct.set $bytes $used (local.get $bytes) (local.get $at)))

  ;; Adds a number and what it is.
  (func $put_as (param $bytes (ref $bytes)) (param $value i64) (param $size i32) (param $what i32)
    (call $put (local.get $bytes) (local.get $value) (local.get $size))
    (call $put (local.get $bytes) (i64.extend_i32_u (local.get $what)) (i32.const 1)))

  (func $put_text (param $bytes (ref $bytes)) (param $text (ref $string))
    (call $reserve (local.get $bytes) (array.len (local.get $text)))
    (array.copy $string $string
      (struct.get $bytes $text (local.get $bytes)) (struct.get $bytes $used (local.get $bytes))
      (local.get $text) (i32.const 0) (array.len (local.get $text)))
    (struct.set $bytes $used (local.get $bytes)
      (i32.add (struct.get $bytes $used (local.get $bytes)) (array.len (local.get $text))))
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u (array.len (local.get $text))) (i32.const 4) (i32.const 13)))

  (func $put_bigint (param $bytes (ref $bytes)) (param $value (ref $bigint))
    (local $digits (ref $magnitude)) (local $index i32)
    (local.set $digits (struct.get $bigint $digits (local.get $value)))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $digits))))
        (call $count)
        (call $put (local.get $bytes)
          (i64.extend_i32_u (array.get $magnitude (local.get $digits) (local.get $index))) (i32.const 4))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $put (local.get $bytes) (i64.extend_i32_u (array.len (local.get $digits))) (i32.const 4))
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u (struct.get $bigint $negative (local.get $value))) (i32.const 1) (i32.const 14)))

  ;; The place of a descriptor in $kinds. One that is not there is a mistake of the code generator, and traps.
  (func $kind_of (param $descriptor (ref $descriptor)) (param $kinds (ref $kinds)) (result i32)
    (local $index i32) (local $kind (ref $kind))
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $kinds))))
        (if (ref.eq
              (local.get $descriptor)
              (struct.get $kind $descriptor (array.get $kinds (local.get $kinds) (local.get $index))))
          (then (return (local.get $index))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    ;; It is that of a built-in type, made by another module.
    (local.set $index (i32.const 0))
    (loop $next
      (local.set $kind (array.get $kinds (local.get $kinds) (local.get $index)))
      (if (struct.get $kind $is_builtin (local.get $kind))
        (then
          (if (call $same_kind (local.get $descriptor) (struct.get $kind $descriptor (local.get $kind)))
            (then (return (local.get $index))))))
      (local.set $index (i32.add (local.get $index) (i32.const 1)))
      (br $next))
    (unreachable))

  ;; Whether two descriptors say the same of a built-in type.
  (func $same_kind (param $left (ref $descriptor)) (param $right (ref $descriptor)) (result i32)
    (if (i32.ne (struct.get $descriptor $kind (local.get $left)) (struct.get $descriptor $kind (local.get $right)))
      (then (return (i32.const 0))))
    (if (i32.ne
          (struct.get $descriptor $case_number (local.get $left))
          (struct.get $descriptor $case_number (local.get $right)))
      (then (return (i32.const 0))))
    (if (i32.ne
          (array.len (struct.get $descriptor $field_names (local.get $left)))
          (array.len (struct.get $descriptor $field_names (local.get $right))))
      (then (return (i32.const 0))))
    (call $equal_values
      (struct.get $descriptor $type_name (local.get $left))
      (struct.get $descriptor $type_name (local.get $right))))

  ;; $values with room for one more.
  (func $with_room (param $values (ref $arguments)) (param $used i32) (result (ref $arguments))
    (local $new (ref $arguments))
    (if (i32.lt_u (local.get $used) (array.len (local.get $values))) (then (return (local.get $values))))
    (local.set $new (array.new_default $arguments (i32.mul (array.len (local.get $values)) (i32.const 2))))
    (array.copy $arguments $arguments
      (local.get $new) (i32.const 0) (local.get $values) (i32.const 0) (local.get $used))
    (local.get $new))

  ;; Writes values for another store. A function, `ref`, `lazy` or `seq` in them is a mistake of the checker, and
  ;; traps.
  (func $copied_out (export "copied_out") (param $values (ref $arguments)) (param $kinds (ref $kinds))
    (result (ref $string))
    (local $bytes (ref $bytes)) (local $todo (ref $arguments)) (local $top i32) (local $value eqref)
    (local $cell (ref null $cell)) (local $length i32) (local $object (ref $object)) (local $parts (ref $values))
    (local $index i32) (local $result (ref $string))
    (local.set $bytes (struct.new $bytes (array.new_default $string (i32.const 64)) (i32.const 0)))
    (local.set $top (array.len (local.get $values)))
    (local.set $todo (array.new_default $arguments (i32.add (local.get $top) (i32.const 16))))
    (array.copy $arguments $arguments
      (local.get $todo) (i32.const 0) (local.get $values) (i32.const 0) (local.get $top))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $top)))
        (call $count)
        (local.set $top (i32.sub (local.get $top) (i32.const 1)))
        (local.set $value (array.get $arguments (local.get $todo) (local.get $top)))
        ;; A list
        (if (ref.test (ref null $cell) (local.get $value))
          (then
            (local.set $cell (ref.cast (ref null $cell) (local.get $value)))
            (local.set $length (i32.const 0))
            (block $last
              (loop $element
                (br_if $last (ref.is_null (local.get $cell)))
                (call $count)
                (local.set $todo (call $with_room (local.get $todo) (local.get $top)))
                (array.set $arguments (local.get $todo) (local.get $top) (struct.get $cell $head (local.get $cell)))
                (local.set $top (i32.add (local.get $top) (i32.const 1)))
                (local.set $length (i32.add (local.get $length) (i32.const 1)))
                (local.set $cell (struct.get $cell $tail (local.get $cell)))
                (br $element)))
            (call $put_as (local.get $bytes) (i64.extend_i32_u (local.get $length)) (i32.const 4) (i32.const 15))
            (br $next)))
        (if (ref.test (ref $object) (local.get $value))
          (then
            (local.set $object (ref.cast (ref $object) (local.get $value)))
            (local.set $parts (call $fields_of (local.get $object)))
            (local.set $index (i32.const 0))
            (block $last
              (loop $part
                (br_if $last (i32.eq (local.get $index) (array.len (local.get $parts))))
                (local.set $todo (call $with_room (local.get $todo) (local.get $top)))
                (array.set $arguments (local.get $todo) (local.get $top)
                  (array.get $values (local.get $parts) (local.get $index)))
                (local.set $top (i32.add (local.get $top) (i32.const 1)))
                (local.set $index (i32.add (local.get $index) (i32.const 1)))
                (br $part)))
            (call $put_as (local.get $bytes)
              (i64.extend_i32_u
                (call $kind_of (struct.get $object $descriptor (local.get $object)) (local.get $kinds)))
              (i32.const 2) (i32.const 16))
            (br $next)))
        (call $put_plain (local.get $bytes) (local.get $value))
        (br $next)))
    (local.set $result (array.new_default $string (struct.get $bytes $used (local.get $bytes))))
    (array.copy $string $string
      (local.get $result) (i32.const 0)
      (struct.get $bytes $text (local.get $bytes)) (i32.const 0) (array.len (local.get $result)))
    (local.get $result))

  ;; Writes a value without parts.
  (func $put_plain (param $bytes (ref $bytes)) (param $value eqref)
    (block $f64 (result (ref $box_f64)) (block $f32 (result (ref $box_f32))
    (block $u32 (result (ref $box_u32)) (block $u16 (result (ref $box_u16)) (block $u8 (result (ref $box_u8))
    (block $i32 (result (ref $box_i32)) (block $i16 (result (ref $box_i16)) (block $i8 (result (ref $box_i8))
    (block $bigint (result (ref $bigint)) (block $u64 (result (ref $box_u64)) (block $i64 (result (ref $box_i64))
    (block $bool (result (ref $box_bool)) (block $string (result (ref $string))
      (local.get $value)
      (br_on_cast $string eqref (ref $string))
      (br_on_cast $bool eqref (ref $box_bool))
      (br_on_cast $i64 eqref (ref $box_i64))
      (br_on_cast $u64 eqref (ref $box_u64))
      (br_on_cast $bigint eqref (ref $bigint))
      (br_on_cast $i8 eqref (ref $box_i8))
      (br_on_cast $i16 eqref (ref $box_i16))
      (br_on_cast $i32 eqref (ref $box_i32))
      (br_on_cast $u8 eqref (ref $box_u8))
      (br_on_cast $u16 eqref (ref $box_u16))
      (br_on_cast $u32 eqref (ref $box_u32))
      (br_on_cast $f32 eqref (ref $box_f32))
      (br_on_cast $f64 eqref (ref $box_f64))
      (drop (ref.cast (ref $unit)))
      (call $put (local.get $bytes) (i64.const 0) (i32.const 1))
      (return))
      (local.set $value)
      (call $put_text (local.get $bytes) (ref.cast (ref $string) (local.get $value)))
      (return))
      (struct.get $box_bool 0)
      (if (then (call $put (local.get $bytes) (i64.const 1) (i32.const 1)))
        (else (call $put (local.get $bytes) (i64.const 2) (i32.const 1))))
      (return))
      (local.set $value)
      (call $put_as (local.get $bytes)
        (struct.get $box_i64 0 (ref.cast (ref $box_i64) (local.get $value))) (i32.const 8) (i32.const 9))
      (return))
      (local.set $value)
      (call $put_as (local.get $bytes)
        (struct.get $box_u64 0 (ref.cast (ref $box_u64) (local.get $value))) (i32.const 8) (i32.const 10))
      (return))
      (local.set $value)
      (call $put_bigint (local.get $bytes) (ref.cast (ref $bigint) (local.get $value)))
      (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 3)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 4)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 5)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 6)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 7)) (return))
      (drop) (call $put_small (local.get $bytes) (local.get $value) (i32.const 8)) (return))
      (local.set $value)
      (call $put_as (local.get $bytes)
        (i64.extend_i32_u
          (i32.reinterpret_f32 (struct.get $box_f32 0 (ref.cast (ref $box_f32) (local.get $value)))))
        (i32.const 4) (i32.const 11))
      (return))
    (local.set $value)
    (call $put_as (local.get $bytes)
      (i64.reinterpret_f64 (struct.get $box_f64 0 (ref.cast (ref $box_f64) (local.get $value))))
      (i32.const 8) (i32.const 12)))

  ;; Writes an integer of at most 32 bits.
  (func $put_small (param $bytes (ref $bytes)) (param $value eqref) (param $what i32)
    (call $put_as (local.get $bytes)
      (i64.extend_i32_u
        (if (result i32) (i32.lt_u (local.get $what) (i32.const 6))
          (then (struct.get $box_signed 0 (ref.cast (ref $box_signed) (local.get $value))))
          (else (struct.get $box_unsigned 0 (ref.cast (ref $box_unsigned) (local.get $value))))))
      (i32.const 4) (local.get $what)))

  ;; The values that `copied_out` has written, also in another store.
  (func $copied_in (export "copied_in") (param $code (ref array)) (param $kinds (ref $kinds)) (result (ref $arguments))
    (local $text (ref $string)) (local $at i32) (local $what i32) (local $stack (ref $arguments)) (local $top i32)
    (local $value eqref) (local $length i32) (local $cell (ref null $cell)) (local $kind (ref $kind))
    (local $digits (ref $magnitude)) (local $result (ref $arguments)) (local $negative i32)
    (local.set $text (ref.cast (ref $string) (local.get $code)))
    (local.set $at (array.len (local.get $text)))
    (local.set $stack (array.new_default $arguments (i32.const 16)))
    (block $end
      (loop $next
        (br_if $end (i32.eqz (local.get $at)))
        (call $count)
        (local.set $at (i32.sub (local.get $at) (i32.const 1)))
        (local.set $what (array.get_u $string (local.get $text) (local.get $at)))
        (block $push
          (block $object (block $list (block $bigint (block $string (block $wide (block $narrow (block $bool (block $unit
            (br_table $unit $bool $bool $narrow $narrow $narrow $narrow $narrow $narrow $wide $wide $narrow $wide
              $string $bigint $list $object (local.get $what)))
            (local.set $value (global.get $the_unit))
            (br $push))
            (local.set $value (struct.new $box_bool (i32.eq (local.get $what) (i32.const 1))))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $value
              (call $narrow
                (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4)))
                (local.get $what)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 8)))
            (local.set $value
              (call $wide
                (call $read_number (local.get $text) (local.get $at) (i32.const 8)) (local.get $what)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $length
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
            (local.set $at (i32.sub (local.get $at) (local.get $length)))
            (local.set $value (call $part_of (local.get $text) (local.get $at) (local.get $length)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 1)))
            (local.set $negative (array.get_u $string (local.get $text) (local.get $at)))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $length
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
            (local.set $digits (array.new_default $magnitude (local.get $length)))
            (block $last
              (loop $digit
                (br_if $last (i32.eqz (local.get $length)))
                (call $count)
                (local.set $length (i32.sub (local.get $length) (i32.const 1)))
                (local.set $at (i32.sub (local.get $at) (i32.const 4)))
                (array.set $magnitude (local.get $digits) (local.get $length)
                  (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
                (br $digit)))
            (local.set $value (struct.new $bigint (local.get $negative) (local.get $digits)))
            (br $push))
            (local.set $at (i32.sub (local.get $at) (i32.const 4)))
            (local.set $length
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 4))))
            (local.set $cell (ref.null $cell))
            (block $last
              (loop $element
                (br_if $last (i32.eqz (local.get $length)))
                (call $count)
                (local.set $length (i32.sub (local.get $length) (i32.const 1)))
                (local.set $top (i32.sub (local.get $top) (i32.const 1)))
                (local.set $cell
                  (struct.new $cell (array.get $arguments (local.get $stack) (local.get $top)) (local.get $cell)))
                (br $element)))
            (local.set $value (local.get $cell))
            (br $push))
          (local.set $at (i32.sub (local.get $at) (i32.const 2)))
          (local.set $kind
            (array.get $kinds (local.get $kinds)
              (i32.wrap_i64 (call $read_number (local.get $text) (local.get $at) (i32.const 2)))))
          (local.set $top
            (i32.sub (local.get $top)
              (array.len
                (struct.get $descriptor $field_names (struct.get $kind $descriptor (local.get $kind))))))
          (local.set $value
            (call_ref $pack
              (struct.get $kind $descriptor (local.get $kind))
              (local.get $stack)
              (local.get $top)
              (struct.get $kind $pack (local.get $kind)))))
        (local.set $stack (call $with_room (local.get $stack) (local.get $top)))
        (array.set $arguments (local.get $stack) (local.get $top) (local.get $value))
        (local.set $top (i32.add (local.get $top) (i32.const 1)))
        (br $next)))
    (local.set $result (array.new_default $arguments (local.get $top)))
    (array.copy $arguments $arguments
      (local.get $result) (i32.const 0) (local.get $stack) (i32.const 0) (local.get $top))
    (local.get $result))

  ;; A number of 32 bits in the box that $what names.
  (func $narrow (param $bits i32) (param $what i32) (result eqref)
    (block $f32 (block $u32 (block $u16 (block $u8 (block $i32 (block $i16 (block $i8
      (br_table $i8 $i16 $i32 $u8 $u16 $u32 $f32 (i32.sub (local.get $what) (i32.const 3))))
      (return (struct.new $box_i8 (local.get $bits))))
      (return (struct.new $box_i16 (local.get $bits))))
      (return (struct.new $box_i32 (local.get $bits))))
      (return (struct.new $box_u8 (local.get $bits))))
      (return (struct.new $box_u16 (local.get $bits))))
      (return (struct.new $box_u32 (local.get $bits))))
    (struct.new $box_f32 (f32.reinterpret_i32 (local.get $bits))))

  ;; The same for 64 bits.
  (func $wide (param $bits i64) (param $what i32) (result eqref)
    (if (i32.eq (local.get $what) (i32.const 9)) (then (return (struct.new $box_i64 (local.get $bits)))))
    (if (i32.eq (local.get $what) (i32.const 10)) (then (return (struct.new $box_u64 (local.get $bits)))))
    (struct.new $box_f64 (f64.reinterpret_i64 (local.get $bits))))

  ;; $length bytes of a text from $start on, as a text of its own.
  (func $part_of (param $text (ref $string)) (param $start i32) (param $length i32) (result (ref $string))
    (local $part (ref $string))
    (local.set $part (array.new_default $string (local.get $length)))
    (array.copy $string $string
      (local.get $part) (i32.const 0) (local.get $text) (local.get $start) (local.get $length))
    (local.get $part))

  ;; ---- Threads

  ;; Begins a work, see `thread_begin`.
  (func (export "thread_start")
    (param $module i32) (param $place i32) (param $held (ref $arguments)) (param $kinds (ref $kinds)) (result i32)
    (call $host_thread_begin (local.get $module) (local.get $place)
      (call $copied_out (local.get $held) (local.get $kinds))))

  ;; Adds a call for each of $values, which one thread makes one after the other.
  (func $give (param $work i32) (param $values (ref $arguments)) (param $kinds (ref $kinds))
    (call $host_thread_give (local.get $work) (call $copied_out (local.get $values) (local.get $kinds))))

  ;; The results of the next `give`. If a call ended in another way, this one ends so, too.
  (func $take (param $work i32) (param $kinds (ref $kinds)) (result (ref $arguments))
    (local $ending i32) (local $first i32) (local $second i32) (local $code (ref array))
    (call $host_thread_take (local.get $work))
    (local.set $code) (local.set $second) (local.set $first) (local.set $ending)
    (call $end_as (local.get $ending) (local.get $first) (local.get $second))
    (call $copied_in (local.get $code) (local.get $kinds)))

  ;; Ends in the same way as a call on another thread, see `enter`. Does nothing if that has returned.
  (func $end_as (param $ending i32) (param $first i32) (param $second i32)
    (if (i32.eqz (local.get $ending)) (then (return)))
    (if (i32.eq (local.get $ending) (i32.const 1))
      (then (throw $failure (local.get $first) (local.get $second))))
    (if (i32.eq (local.get $ending) (i32.const 2)) (then (throw $exit (local.get $first))))
    (throw $cancelled))

  ;; Waits until fewer than $limit calls have not ended.
  (func $wait_for_fewer (param $work i32) (param $limit i32)
    (call $end_as (call $host_thread_wait (local.get $work) (local.get $limit))))

  ;; How many elements of a list go to a thread at once. A list of up to 512 elements goes one by one, since each can
  ;; take long. A longer one makes 512 calls at most, so that many small calls cost little.
  (func $chunk_for (param $list (ref null $cell)) (result i32) (local $length i32)
    (block $end
      (loop $next
        (br_if $end (ref.is_null (local.get $list)))
        (call $count)
        (local.set $length (i32.add (local.get $length) (i32.const 1)))
        (local.set $list (struct.get $cell $tail (local.get $list)))
        (br $next)))
    (i32.shr_u (i32.add (local.get $length) (i32.const 511)) (i32.const 9)))

  ;; `Thread.map` for a work that has no calls yet.
  (func (export "thread_map") (param $work i32) (param $kinds (ref $kinds)) (param $list (ref null $cell))
    (result (ref null $cell))
    (local $rest (ref null $cell)) (local $first (ref $cell)) (local $last (ref $cell)) (local $new (ref $cell))
    (local $chunk i32) (local $calls i32) (local $index i32) (local $values (ref $arguments))
    ;; Stands in front of the results.
    (local.set $first (struct.new $cell (ref.null eq) (ref.null $cell)))
    (local.set $last (local.get $first))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $chunk (call $chunk_for (local.get $list)))
        (local.set $rest (local.get $list))
        (block $end
          (loop $next
            (br_if $end (ref.is_null (local.get $rest)))
            (local.set $values (array.new_default $arguments (local.get $chunk)))
            (local.set $index (i32.const 0))
            (block $full
              (loop $element
                (br_if $full (ref.is_null (local.get $rest)))
                (br_if $full (i32.eq (local.get $index) (local.get $chunk)))
                (call $count)
                (array.set $arguments (local.get $values) (local.get $index)
                  (struct.get $cell $head (local.get $rest)))
                (local.set $rest (struct.get $cell $tail (local.get $rest)))
                (local.set $index (i32.add (local.get $index) (i32.const 1)))
                (br $element)))
            (call $give (local.get $work)
              (call $slice (local.get $values) (i32.const 0) (local.get $index)) (local.get $kinds))
            (local.set $calls (i32.add (local.get $calls) (i32.const 1)))
            (br $next)))
        (block $end
          (loop $next
            (br_if $end (i32.eqz (local.get $calls)))
            (local.set $calls (i32.sub (local.get $calls) (i32.const 1)))
            (local.set $values (call $take (local.get $work) (local.get $kinds)))
            (local.set $index (i32.const 0))
            (block $done
              (loop $element
                (br_if $done (i32.eq (local.get $index) (array.len (local.get $values))))
                (call $count)
                (local.set $new
                  (struct.new $cell
                    (array.get $arguments (local.get $values) (local.get $index)) (ref.null $cell)))
                (struct.set $cell $tail (local.get $last) (local.get $new))
                (local.set $last (local.get $new))
                (local.set $index (i32.add (local.get $index) (i32.const 1)))
                (br $element)))
            (br $next))))
      (call $host_thread_end (local.get $work))
      (return (struct.get $cell $tail (local.get $first))))
    (call $host_thread_end (local.get $work))
    (throw_ref))

  ;; `Thread.serve` for a work that has no calls yet. At most $count of them run at once.
  (func (export "thread_serve")
    (param $work i32) (param $kinds (ref $kinds)) (param $count i64) (param $next (ref $function))
    (local $limit i32) (local $value eqref)
    (local.set $limit
      (i32.wrap_i64
        (select (i64.const 1)
          (select (i64.const 1024) (local.get $count) (i64.gt_s (local.get $count) (i64.const 1024)))
          (i64.lt_s (local.get $count) (i64.const 1)))))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (block $end
          (loop $again
            (call $count)
            ;; First, so that no value waits here for its turn.
            (call $wait_for_fewer (local.get $work) (local.get $limit))
            (local.set $value
              (call $apply_many (local.get $next) (array.new_fixed $arguments 1 (global.get $the_unit))))
            ;; `None`
            (br_if $end (i32.eqz (ref.test (ref $object_value) (local.get $value))))
            ;; Nobody owns the value until it is given, so Ctrl-C has to wait, as in a cleanup.
            (call $begin_cleanup)
            (call $give (local.get $work)
              (array.new_fixed $arguments 1 (struct.get $object_value 1 (ref.cast (ref $object_value) (local.get $value))))
              (local.get $kinds))
            (call $end_cleanup)
            (call $cleaned)
            (br $again)))
        (call $wait_for_fewer (local.get $work) (i32.const 1)))
      (call $host_thread_finish (local.get $work))
      (return))
    (call $host_thread_finish (local.get $work))
    (throw_ref))

  ;; `Thread.both` for two works that have no calls yet.
  (func (export "thread_both")
    (param $left i32) (param $left_kinds (ref $kinds)) (param $right i32) (param $right_kinds (ref $kinds))
    (result eqref eqref)
    (local $first eqref) (local $second eqref) (local $nothing (ref $arguments))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $nothing (array.new_fixed $arguments 1 (global.get $the_unit)))
        (call $give (local.get $left) (local.get $nothing) (local.get $left_kinds))
        (call $give (local.get $right) (local.get $nothing) (local.get $right_kinds))
        (local.set $first
          (array.get $arguments (call $take (local.get $left) (local.get $left_kinds)) (i32.const 0)))
        (local.set $second
          (array.get $arguments (call $take (local.get $right) (local.get $right_kinds)) (i32.const 0))))
      (call $host_thread_end (local.get $left))
      (call $host_thread_end (local.get $right))
      (return (local.get $first) (local.get $second)))
    (call $host_thread_end (local.get $left))
    (call $host_thread_end (local.get $right))
    (throw_ref))

  ;; Calls $callee with each argument that $code holds, and writes the results, all of it for other stores.
  (func $call_copied (export "call_copied")
    (param $callee (ref struct)) (param $code (ref array)) (param $kinds (ref array)) (result (ref array))
    (local $known (ref $kinds)) (local $function (ref $function)) (local $values (ref $arguments)) (local $index i32)
    (local.set $known (ref.cast (ref $kinds) (local.get $kinds)))
    (local.set $function (ref.cast (ref $function) (local.get $callee)))
    ;; If values were handed over, nobody owns them before the call, so Ctrl-C has to wait.
    (call $begin_cleanup)
    (local.set $values (call $copied_in (local.get $code) (local.get $known)))
    ;; The function counts before it has its argument. If it could ask for Ctrl-C there, the value would be lost. So
    ;; this asks now, where a stop is only noted, and the next question comes much later.
    (if (i32.lt_u (global.get $countdown) (i32.const 64)) (then (call $check)))
    (call $end_cleanup)
    (block $end
      (loop $next
        (br_if $end (i32.eq (local.get $index) (array.len (local.get $values))))
        (array.set $arguments (local.get $values) (local.get $index)
          (call $apply_many (local.get $function)
            (array.new_fixed $arguments 1 (array.get $arguments (local.get $values) (local.get $index)))))
        (call $count)
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $next)))
    (call $copied_out (local.get $values) (local.get $known)))

  ;; ---- Locks

  ;; A lock with a level and what it guards.
  (func (export "lock_make") (param $level i64) (param $value eqref) (param $kinds (ref $kinds))
    (result (ref $object_number))
    ;; A level out of range is a RuntimeCheck.
    (if (i64.gt_u (local.get $level) (i64.const 4294967294))
      (then (throw $failure (i32.const -1) (i32.const 4))))
    (struct.new $object_number
      ;; ObjectFormId::Lock
      (ref.as_non_null (array.get $descriptors (global.get $descriptors) (i32.const 14)))
      (call $host_lock_make
        (call $copied_out (array.new_fixed $arguments 1 (local.get $value)) (local.get $kinds))
        (local.get $level))))

  ;; Takes a lock. What it guards.
  (func $lock_take (param $lock i64) (param $kinds (ref $kinds)) (result eqref)
    (local $refusal i32) (local $code (ref array))
    (call $host_lock_take (local.get $lock))
    (local.set $code) (local.set $refusal)
    ;; LockRefusal and RuntimeCheck: broken, wrong order.
    (if (local.get $refusal)
      (then (throw $failure (i32.const -1) (i32.add (local.get $refusal) (i32.const 1)))))
    (array.get $arguments (call $copied_in (local.get $code) (local.get $kinds)) (i32.const 0)))

  ;; `Lock.read`. The lock is held until the function has returned, as for a change.
  (func (export "lock_read")
    (param $lock (ref $object_number)) (param $function (ref $function)) (param $kinds (ref $kinds)) (result eqref)
    (local $number i64) (local $result eqref)
    (local.set $number (struct.get $object_number 1 (local.get $lock)))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $result
          (call $apply_many (local.get $function)
            (array.new_fixed $arguments 1 (call $lock_take (local.get $number) (local.get $kinds))))))
      (call $host_lock_leave (local.get $number))
      (return (local.get $result)))
    ;; Nothing was changed, so the lock stays whole. If it was not taken, this does nothing.
    (call $host_lock_leave (local.get $number))
    (throw_ref))

  ;; `Lock.change`. The function gets a cell with the value.
  (func (export "lock_change")
    (param $lock (ref $object_number)) (param $function (ref $function)) (param $kinds (ref $kinds)) (result eqref)
    (local $number i64) (local $cell (ref $ref)) (local $result eqref)
    (local.set $number (struct.get $object_number 1 (local.get $lock)))
    (block $threw (result exnref)
      (try_table (catch_all_ref $threw)
        (local.set $cell
          (struct.new $ref (call $lock_take (local.get $number) (local.get $kinds)) (i32.const 0)))
        (local.set $result
          (call $apply_many (local.get $function) (array.new_fixed $arguments 1 (local.get $cell))))
        (call $host_lock_change (local.get $number)
          (call $copied_out
            (array.new_fixed $arguments 1 (struct.get $ref $content (local.get $cell))) (local.get $kinds))))
      (return (local.get $result)))
    ;; If the lock was not taken, this does nothing.
    (call $host_lock_break (local.get $number))
    (throw_ref))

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
  ;;   5 Failed      exit code       0             see `leave_loaded` and `take_last_words`
  ;;
  ;; A trap is not caught; the call of `enter` fails with it, and the host has to call `recover`.
  ;;
  ;; Requirement: a host function that calls back passes on the error it gets from callBack(), whatever else
  ;; it does. It must not go on as if nothing had happened: this module would still hold state of the program
  ;; that was stopped.
  (func $enter (export "enter") (param $program (ref $program)) (result i32 i32 i32)
    (local $first i32) (local $second i32)
    (local $ending i32)
    ;; What an earlier program left behind. During a cleanup this is not the outermost call, and the program
    ;; that is cleaning up still needs both.
    (if (i32.eqz (global.get $cleaning))
      (then
        (global.set $stop_later (i32.const 0))
        (global.set $cleanup_started (i32.const 0))
        (global.set $last_words (ref.null $string))))
    (call $run (local.get $program))
    (local.set $second)
    (local.set $first)
    (local.set $ending)
    (local.get $ending) (local.get $first) (local.get $second))

  ;; Does so, but keeps what an earlier program left behind.
  (func $run (param $program (ref $program)) (result i32 i32 i32)
    (local $first i32) (local $second i32)
    (block $on_foreign
      (block $on_cancelled
        (block $on_failed (result i32)
          (block $on_exit (result i32)
            (block $on_failure (result i32 i32)
              (try_table
                (catch $failure $on_failure) (catch $exit $on_exit) (catch $cancelled $on_cancelled)
                (catch $failed $on_failed) (catch_all $on_foreign)
                (call_ref $program (local.get $program)))
              (return (i32.const 0) (i32.const 0) (i32.const 0)))
            (local.set $second)
            (local.set $first)
            (return (i32.const 1) (local.get $first) (local.get $second)))
          (local.set $first)
          (return (i32.const 2) (local.get $first) (i32.const 0)))
        (local.set $first)
        (return (i32.const 5) (local.get $first) (i32.const 0)))
      (return (i32.const 3) (i32.const 0) (i32.const 0)))
    (i32.const 4) (i32.const 0) (i32.const 0))

  ;; The same for a call of a function value that the host kept, once no program is running any more. The fourth
  ;; result is what it returned, if it did.
  (global $kept_callee (mut (ref null struct)) (ref.null struct))
  (global $kept_code (mut (ref null array)) (ref.null array))
  (global $kept_result (mut eqref) (ref.null eq))
  (func $call_kept (type $program)
    (global.set $kept_result
      (call $call_described
        (ref.as_non_null (global.get $kept_callee)) (ref.as_non_null (global.get $kept_code)))))
  (elem declare func $call_kept)
  ;; The same for `call_copied`.
  (global $kept_kinds (mut (ref null array)) (ref.null array))
  (func $call_kept_copied (type $program)
    (global.set $kept_result
      (ref.cast (ref $string)
        (call $call_copied
          (ref.as_non_null (global.get $kept_callee))
          (ref.as_non_null (global.get $kept_code))
          (ref.as_non_null (global.get $kept_kinds))))))
  (elem declare func $call_kept_copied)
  (func (export "enter_copied") (param $callee (ref struct)) (param $code (ref array)) (param $kinds (ref array))
    (result i32 i32 i32 eqref)
    (local $result eqref)
    (global.set $kept_callee (local.get $callee))
    (global.set $kept_code (local.get $code))
    (global.set $kept_kinds (local.get $kinds))
    (global.set $kept_result (ref.null eq))
    (call $enter (ref.func $call_kept_copied))
    (local.set $result (global.get $kept_result))
    (global.set $kept_callee (ref.null struct))
    (global.set $kept_code (ref.null array))
    (global.set $kept_kinds (ref.null array))
    (global.set $kept_result (ref.null eq))
    (local.get $result))
  (func (export "enter_kept") (param $callee (ref struct)) (param $code (ref array)) (result i32 i32 i32 eqref)
    (local $result eqref)
    (global.set $kept_callee (local.get $callee))
    (global.set $kept_code (local.get $code))
    (global.set $kept_result (ref.null eq))
    (call $enter (ref.func $call_kept))
    ;; Nothing is kept any longer than needed.
    (local.set $result (global.get $kept_result))
    (global.set $kept_callee (ref.null struct))
    (global.set $kept_code (ref.null array))
    (global.set $kept_result (ref.null eq))
    (local.get $result))

  ;; Makes this module's state right again after a trap, which skips the code that does so otherwise. To be
  ;; called once no program is running any more.
  (func (export "recover")
    (global.set $era (i32.add (global.get $era) (i32.const 1)))
    (global.set $countdown (global.get $interval))
    (global.set $cleaning (i32.const 0))
    (global.set $stop_later (i32.const 0))
    (global.set $cleanup_started (i32.const 0))
    (global.set $last_words (ref.null $string))
    (global.set $kept_callee (ref.null struct))
    (global.set $kept_code (ref.null array))
    (global.set $kept_kinds (ref.null array))
    (global.set $kept_result (ref.null eq)))
)
