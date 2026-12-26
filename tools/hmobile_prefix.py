"""Screen 120 s and 600 s prefixes of one HMobile soak without changing acceptance."""
import argparse
import csv
from pathlib import Path
from tempfile import TemporaryDirectory

if __package__:
    from .hmobile_report import report
else:
    from hmobile_report import report


def screen(path, seconds):
    with TemporaryDirectory() as folder:
        prefix = Path(folder) / "prefix.csv"
        with path.open(newline="") as source, prefix.open("w", newline="") as dest:
            reader = csv.DictReader(source)
            writer = csv.DictWriter(dest, reader.fieldnames)
            writer.writeheader()
            start = None
            for row in reader:
                t = float(row["present_s"])
                if start is None:
                    start = t
                writer.writerow(row)
                if t - start >= seconds:
                    break
            else:
                raise ValueError(f"Missing {seconds} s of continuous data")
        print(f"First {seconds} s only, through {t-start:.6f} s")
        return report(prefix, input_720p=True, sustained=True, prefix_seconds=seconds)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    args = parser.parse_args()
    try:
        failures = [screen(args.csv, duration) for duration in (120, 600)]
        raise SystemExit(int(any(failures)))
    except (ValueError, OSError, KeyError, TypeError) as error:
        parser.error(str(error))
