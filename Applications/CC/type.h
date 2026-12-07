/*
 *	Types. Reorganized so we can do some vaguely proper type management
 *
 */
#define PTR(x)		((x) & 7)		/* 7 deep should be loads */
/* These are orderd for promotion rules */
#define UNSIGNED	0x08
#define CCHAR		0x00			/* 00-7F - integer */
#define CSHORT		0x10
#define	CLONG		0x20
#define CLONGLONG	0x30
#define UCHAR		0x08
#define USHORT		0x18
#define ULONG		0x28
#define ULONGLONG	0x38
#define	FLOAT		0x80
#define DOUBLE		0x90
#define VOID		0xA0
#define ELLIPSIS	0xB0

#define UNKNOWN		0xFE
#define ANY		0xFF

#define PTRTO		1			/* Use with care for comparisons */

/* For non simple types the information index: the symbol that holds the
   complex type.  Ten bits of a 16-bit type word, so only the first 1024
   symbols can describe a struct, an array or a function, and a program
   with more wrapped into the class bits.  A PC build (PC_TABLES) has no
   board to fit, so its type word is 32 bits with the class at the top
   and 27 bits of index: the same rules at a different width.

   The armm0 compiler takes the wide word too - the board's own passes,
   hosted on a 32-bit ARM where a type is an `unsigned` of 32 bits
   anyway, and the host gate builds sized like them.  Its 2048 symbols
   (compiler.h) never fitted ten bits: a function type made after the
   1024th symbol pointed at another symbol, which had no argument list,
   and cc1 stopped with "narg".  PETSCII Robots crossed the line when
   0.31's runtime headers grew (0.31's board test), and the tables stay
   as they were. */
#if defined(PC_TABLES) || defined(CPU_armm0)
#define WIDE_TYPES
#endif
#ifdef WIDE_TYPES
#define INFO(x)		(((x) >> 3) & 0x7FFFFFF)

#define CLASS(x)	((x) & 0xC0000000)
#else
#define INFO(x)		(((x) >> 3) & 0x3FF)

#define CLASS(x)	((x) & 0xC000)
#endif
#define IS_SIMPLE(x)	(CLASS(x) == C_SIMPLE)
#define IS_STRUCT(x)	(CLASS(x) == C_STRUCT)
#define IS_FUNCTION(x)	(CLASS(x) == C_FUNCTION)
#define IS_ARRAY(x)	(CLASS(x) == C_ARRAY)

#define BASE_TYPE(x)	((x) & ~7)
#define IS_ARITH(x)	(!PTR(x) && (x) < VOID)
#define IS_INTARITH(x)	(!PTR(x) && (x) < FLOAT)
#define IS_INTORPTR(x)	((x) < (FLOAT | 7))
/* float or double: an arithmetic type that is not an integer one */
#define IS_FLOATING(x)	(IS_ARITH(x) && !IS_INTARITH(x))

#define C_SIMPLE	0x0000
#ifdef WIDE_TYPES
#define C_STRUCT	0x40000000
#define C_FUNCTION	0x80000000
#define C_ARRAY		0xC0000000

#define C_ANY		0xFFFFFFFF	/* Special compiler internal */
#else
#define C_STRUCT	0x4000
#define C_FUNCTION	0x8000
#define C_ARRAY		0xC000		/* and other special later ? */

#define C_ANY		0xFFFF		/* Special compiler internal */
#endif

extern unsigned type_deref(unsigned t);
extern unsigned type_ptr(unsigned t);
extern unsigned type_addpointer(unsigned t, unsigned ptr);
extern unsigned type_canonical(unsigned t);
extern unsigned type_sizeof(unsigned t);
extern unsigned type_alignof(unsigned t);
extern unsigned type_ptrscale(unsigned t);
extern unsigned type_scale(unsigned t);
extern unsigned type_addrof(unsigned t);
extern unsigned type_ptrscale_binop(unsigned op, struct node *l, struct node *r, unsigned *rtype);
extern int type_pointermatch(struct node *l, struct node *r);
extern int type_pointerconv(struct node *r, unsigned lt, unsigned warn);
extern int type_func_compatible(unsigned lt, unsigned rt, unsigned *keep);
extern int type_is_pointer_object(unsigned t);

extern unsigned deffunctype;	/* Type number for int foo(); */
extern unsigned voltrack;	/* Track volatile possibility */
