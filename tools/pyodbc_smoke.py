"""Round-trips common types through the driver with pyodbc.

usage: pyodbc_smoke.py <path to libifxodbc.so> [database]
"""

import datetime
import decimal
import sys

import pyodbc


def main() -> int:
    driver = sys.argv[1]
    database = sys.argv[2] if len(sys.argv) > 2 else "ifxodbc_test"
    conn = pyodbc.connect(
        f"DRIVER={driver};HOST=127.0.0.1;SERVICE=9088;SERVER=informix;"
        f"UID=informix;PWD=in4mix;DATABASE={database}",
        autocommit=True,
    )
    # No SQL*W entry points yet, so keep pyodbc on the narrow API.
    conn.setencoding(encoding="utf-8")
    conn.setdecoding(pyodbc.SQL_CHAR, encoding="utf-8")
    conn.setdecoding(pyodbc.SQL_WCHAR, encoding="utf-8")
    cur = conn.cursor()
    cur.execute("drop table if exists pyodbc_smoke")
    cur.execute(
        "create table pyodbc_smoke (id integer, name varchar(40), amount decimal(12,2),"
        " born date, seen datetime year to second, ok boolean, ratio float)"
    )

    row = (1, "Ada", decimal.Decimal("1234.56"), datetime.date(1815, 12, 10),
           datetime.datetime(2026, 11, 29, 18, 30, 0), True, 0.125)
    cur.execute("insert into pyodbc_smoke values (?, ?, ?, ?, ?, ?, ?)", *row)
    cur.execute("insert into pyodbc_smoke values (?, ?, ?, ?, ?, ?, ?)", 2, *([None] * 6))

    got = cur.execute("select * from pyodbc_smoke order by id").fetchall()
    failures = []
    if tuple(got[0]) != row:
        failures.append(f"row 1: expected {row}, got {tuple(got[0])}")
    if tuple(got[1])[1:] != (None,) * 6:
        failures.append(f"row 2: expected NULLs, got {tuple(got[1])}")
    if [t.table_name for t in cur.tables(table="pyodbc_smoke")] != ["pyodbc_smoke"]:
        failures.append("SQLTables did not list pyodbc_smoke")

    cur.execute("drop table pyodbc_smoke")
    for f in failures:
        print("FAIL", f)
    print("pyodbc smoke:", "FAIL" if failures else "PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
