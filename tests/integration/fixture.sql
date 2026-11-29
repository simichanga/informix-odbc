-- Fixture for tests/integration/test_type_probe.cpp, which creates the same
-- table itself. Kept for running by hand through dbaccess.
--
-- DATE literals here are MM/DD/YYYY for dbaccess's default locale; the
-- driver pins DBDATE=Y4MD-, so the C++ test uses YYYY-MM-DD.

drop table if exists type_probe;

create table type_probe (
    id            serial not null,
    col_smallint  smallint,
    col_integer   integer,
    col_bigint    bigint,
    col_char      char(10),
    col_varchar   varchar(32),
    col_decimal   decimal(10,2),
    col_date      date,
    col_datetime  datetime year to second
);

-- Row "positive": every column a representative non-NULL value.
insert into type_probe (col_smallint, col_integer, col_bigint, col_char, col_varchar,
                         col_decimal, col_date, col_datetime)
values (12345, 1234567890, 123456789012345, 'hello', 'world varchar',
        12345.67, DATE('07/29/2026'), DATETIME(2026-07-29 12:34:56) YEAR TO SECOND);

-- Row "negative": same shape, negative/small-magnitude values, to exercise
-- the DECIMAL sign/complement path and confirm two's-complement integers.
insert into type_probe (col_smallint, col_integer, col_bigint, col_char, col_varchar,
                         col_decimal, col_date, col_datetime)
values (-12345, -2147483000, -123456789012345, 'ab', 'x',
        -99.99, DATE('01/01/2000'), DATETIME(2000-01-01 00:00:00) YEAR TO SECOND);

-- Row "all NULL": every nullable column NULL, to exercise every type's NULL
-- sentinel in one shot.
insert into type_probe (col_smallint, col_integer, col_bigint, col_char, col_varchar,
                         col_decimal, col_date, col_datetime)
values (null, null, null, null, null, null, null, null);
