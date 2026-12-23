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
;; Rule: whatever generated code catches, it throws on. Only `enter` ends an exception, and a cleanup's own one
;; is dropped only where another is under way, as above. This module relies on it: after an exception it
;; expects the program to end.
(module
  ;; What `enter` runs: a program takes nothing and returns nothing.
  (type $program (func))

  ;; Asks the host whether Ctrl-C was pressed. Parameter: InterruptPhase; result: InterruptAnswer.
  (import "host" "poll" (func $poll (param $phase i32) (result i32)))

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
