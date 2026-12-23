// Globals of every kind tools/hj_dwarf prints, for tests/test_dwarf.py. Built as a shared library with -g.
#include <stddef.h>

typedef unsigned long Count;
typedef struct Node Node;
struct Node { int value; Node *next; };
enum Color { RED, GREEN = 5, BLUE };
union Number { int i; double d; char bytes[8]; };
struct Flags { unsigned ready : 1; unsigned level : 3; int rest; };
struct Outer { struct { short x, y; } point; Count counts[2]; const char *label; };

int counter = 1;
static double ratio;
long long big;
unsigned short small;
char letters[16];
int grid[3][4];
const char *message = "hello";
char *const fixed = NULL;
volatile int flag;
Count total;
Node head;
Node *list = &head;
enum Color color = GREEN;
union Number number;
struct Flags flags;
struct Outer outer;
int (*callback)(double, const char *);
void (*handlers[2])(void);
_Bool done;
const double weights[2] = { 1, 2 };

int tick(void)
{
    static int calls;
    return ++calls + (int)ratio;
}
