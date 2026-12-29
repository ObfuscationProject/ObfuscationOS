"""Check the calculator against Decimal at working and result precision."""
from decimal import Decimal, localcontext
from operator import add, sub, mul, truediv, mod
import random
import subprocess
import sys


def cases():
    randoms = random.Random(314159)

    def number():
        digits = randoms.randint(1, 40)
        return Decimal(randoms.randrange(1, 10**digits) * randoms.choice((1, -1))).scaleb(randoms.randint(-60, 60))

    with localcontext() as working:
        working.prec = 40
        for symbol, operation in (("+", add), ("-", sub), ("*", mul), ("/", truediv), ("%", mod)):
            for _ in range(1000):
                x, y = number(), number()
                with localcontext() as exact:
                    if symbol == "%":
                        exact.prec = 200  # the integer quotient need not fit in the result
                    value = operation(x, y)
                with localcontext() as result:
                    result.prec = 34
                    yield f"{x}{symbol}{y}", +value


def main():
    tests = list(cases())
    output = subprocess.run([sys.argv[1]], input="".join(expr + "\n" for expr, _ in tests),
                            text=True, stdout=subprocess.PIPE, check=True).stdout.splitlines()
    for (expr, expected), got in zip(tests, output, strict=True):
        if got == "error" or Decimal(got) != expected:
            raise AssertionError(f"{expr} gave {got}, expected {expected}")
    print(f"PASS {len(tests)} calculator comparisons with decimal")


if __name__ == "__main__":
    main()
