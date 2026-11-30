<!-- 由 tools/gen_stdlib_docs.py 生成：examples/lib/dates.ths 的 intent 与 example。不要手改。 -->

# dates

edition 2027

## pub fn days_from_civil(year: Int, month: Int, day: Int) -> Int

年月日 → 距 1970-01-01 的天数。

```text
example days_from_civil(1970, 1, 1) => 0
example days_from_civil(1970, 1, 2) => 1
example days_from_civil(1969, 12, 31) => (-1)
```

## pub fn civil_from_seconds(seconds: Int) -> Civil

Unix 秒 → UTC 年月日。

```text
example civil_from_seconds(0) => Civil.On(1970, 1, 1)
example civil_from_seconds(86400) => Civil.On(1970, 1, 2)
example civil_from_seconds(1700000000) => Civil.On(2023, 11, 14)
```

## pub fn iso_date(seconds: Int) -> Text

UTC 日期，`YYYY-MM-DD`。

```text
example iso_date(0) => "1970-01-01"
example iso_date(1700000000) => "2023-11-14"
example iso_date((-86400)) => "1969-12-31"
```

## pub fn iso_datetime(seconds: Int) -> Text

UTC 时间，`YYYY-MM-DDTHH:MM:SSZ`。

```text
example iso_datetime(0) => "1970-01-01T00:00:00Z"
example iso_datetime(1700000000) => "2023-11-14T22:13:20Z"
```

## pub fn weekday(seconds: Int) -> Int

星期几：0 = 周日，1 = 周一，… 6 = 周六。

```text
example weekday(0) => 4
example weekday(86400) => 5
example weekday((-86400)) => 3
```
