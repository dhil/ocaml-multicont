#define CAML_INTERNALS

#include <caml/mlvalues.h> // provides basic CAML macros and type definitions
#include <caml/fail.h>     // provides [caml_raise_out_of_memory]
#include <caml/alloc.h>    // provides [caml_alloc_1]
#include <caml/fiber.h>    // provides Stack_* macros, [struct stack_info]
#include <caml/memory.h>   // provides CAMLparam* and CAMLreturn* macros
#include <caml/misc.h>     // provides [CAMLnoalloc] macro
#include <caml/version.h>  // provides OCaml versioning macros

#include <string.h>

#ifdef NATIVE_CODE
#include <caml/stack.h>
#include <caml/frame_descriptors.h>
#endif

#include "fiber_primitives.h" // provides [MULTICONT_NEXT_FIBER_ID]
                              // generator.

// Before 5.2, continuations store the head of a NULL-terminated stack chain.
// OCaml 5.2 through 5.5 also store the tail in a second field.
// In 5.6, continuations store only the tail, whose parent is the head.
#define MULTICONT_TWO_FIELDS (OCAML_VERSION >= 50200 && OCAML_VERSION < 50600)
#define MULTICONT_CIRCULAR (OCAML_VERSION >= 50600)

CAMLprim value multicont_promote(value k) {
  CAMLparam1(k);
  CAMLlocal1(r);

  value null_stk = Val_ptr(NULL);

#if MULTICONT_TWO_FIELDS
  r = caml_alloc_2(Cont_tag, null_stk, null_stk);
#else
  r = caml_alloc_1(Cont_tag, null_stk);
#endif

  // Move the stack from [k] to [r]
  {
    struct stack_info *stack = Ptr_val(caml_continuation_use(k));
    // Prevent the GC from running between [caml_continuation_use] and
    // [caml_continuation_replace]
    CAMLnoalloc;
    caml_continuation_replace(r, stack);
#if MULTICONT_TWO_FIELDS
    caml_modify(&Field(r, 1), Field(k, 1));
#endif
  }

  CAMLreturn(r);
}

static void free_stack_chain(struct stack_info *stack) {
  while (stack != NULL) {
    struct stack_info *next = Stack_parent(stack);
    caml_free_stack(stack);
    stack = next;
  }
}

CAMLprim value multicont_clone_continuation(value k) {
  CAMLparam1(k);      // input continuation object
  CAMLlocal1(kclone); // resulting continuation object clone

  intnat space_used;
  value null_stk = Val_ptr(NULL);

  struct stack_info *source,    // original stack segment pointed to by [k]
                    *current,   // iterator; points to the current stack segment
                    *clone,     // clone of [current]
                    *result = NULL; // head of the cloned stack chain
  struct stack_info **link = &result;

  // Allocate an OCaml object with the continuation tag
#if MULTICONT_TWO_FIELDS
  kclone = caml_alloc_2(Cont_tag, null_stk, null_stk);
#else
  kclone = caml_alloc_1(Cont_tag, null_stk);
#endif
  source = Ptr_val(caml_continuation_use(k));
  {
    // Prevent the GC from running between the use of
    // [caml_continuation_use] and [caml_continuation_replace]
    CAMLnoalloc;

#if MULTICONT_CIRCULAR
    current = Stack_parent(source);
    struct stack_info *end = current;
#else
    current = source;
    struct stack_info *end = NULL;
#endif

    // Copy each stack segment in the chain
    do {
      space_used = Stack_high(current) - (value*)current->sp;

      int64_t fiber_id;
#ifdef UNIQUE_FIBERS
      fiber_id = MULTICONT_NEXT_FIBER_ID;
#else
      fiber_id = current->id;
#endif

      // Allocate a fresh stack segment the size of [current]
      clone = caml_alloc_stack_noexc(Stack_high(current) - Stack_base(current),
                                     Stack_handle_value(current),
                                     Stack_handle_exception(current),
                                     Stack_handle_effect(current),
                                     fiber_id);
      if (!clone) {
        caml_continuation_replace(k, source);
        free_stack_chain(result);
        goto out_of_memory;
      }

      // Copy the contents of [current] onto [clone]
      memcpy(Stack_high(clone) - space_used,
             Stack_high(current) - space_used,
             space_used * sizeof(value));

#ifdef NATIVE_CODE
      // Rewrite exception pointer on the new stack segment
      clone->exception_ptr = current->exception_ptr;
      caml_rewrite_exception_stack(current, (value**)&clone->exception_ptr, clone);
#endif

      // Set stack pointer on [clone]
      clone->sp = Stack_high(clone) - space_used;

      // Prepare to handle the next stack segment
      *link = clone;
      link = &Stack_parent(clone);
      current = Stack_parent(current);
    } while (current != end);

#if MULTICONT_TWO_FIELDS
    caml_modify(&Field(kclone, 1), Val_ptr(clone));
#endif

    caml_continuation_replace(k, source);
#if MULTICONT_CIRCULAR
    *link = result;
    caml_continuation_replace(kclone, clone);
#else
    caml_continuation_replace(kclone, result);
#endif
  }

  CAMLreturn(kclone);

out_of_memory:
  caml_raise_out_of_memory();
}

CAMLprim value multicont_drop_continuation(value k) {
  CAMLparam1(k);
  struct stack_info *stack = Ptr_val(caml_continuation_use(k));
#if MULTICONT_CIRCULAR
  struct stack_info *head = Stack_parent(stack);
  Stack_parent(stack) = NULL;
  stack = head;
#endif
  free_stack_chain(stack);
  CAMLreturn(Val_unit);
}
