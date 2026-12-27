/* Configuration of PCRE2 for regular expressions of level scripts, every source file is compiled with -DHAVE_CONFIG_H,
   so "pcre2_internal.h" includes this file. The source files are not changed, but only the ones needed to compile and
   match an expression are here - the 8-bit library without Unicode, JIT, substitutions and the DFA matcher.
   Review "src/config.h.generic" of the new version before reusing this file after an upgrade. */

#define PCRE2_CODE_UNIT_WIDTH 8
#define PCRE2_STATIC 1

#define SUPPORT_PCRE2_8 1

#define HAVE_ASSERT_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_LIMITS_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRING_H 1

#define PCRE2_EXPORT

/* Lower limits are set by the class RegularExpression */
#define HEAP_LIMIT 20000000
#define LINK_SIZE 2
#define MATCH_LIMIT 10000000
#define MATCH_LIMIT_DEPTH MATCH_LIMIT
#define MAX_NAME_COUNT 10000
#define MAX_NAME_SIZE 128
#define MAX_VARLOOKBEHIND 255
/* LF */
#define NEWLINE_DEFAULT 2
#define PARENS_NEST_LIMIT 250
