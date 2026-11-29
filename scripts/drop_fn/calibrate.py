"""Fit a monotone drop curve from tracked note centers.

Input CSV columns: track_id,timestamp_ms,y. Use one speed and one capture
geometry per file. Both recordings (PTS) and live frame timestamps are valid.
Use isolated tap notes and follow each center through the judgment line.
"""

import argparse
from bisect import bisect_right
from collections import defaultdict
import csv
from math import ceil, isfinite
from statistics import median


def read_tracks(path, hit_y):
    tracks = defaultdict(list)
    with open(path, newline="", encoding="utf-8-sig") as source:
        reader = csv.DictReader(source)
        if not {"track_id", "timestamp_ms", "y"} <= set(reader.fieldnames or []):
            raise ValueError(f"{path}: expected track_id,timestamp_ms,y")
        for row in reader:
            try:
                track_id = row["track_id"]
                timestamp, y = float(row["timestamp_ms"]), float(row["y"])
                if not track_id or not all(map(isfinite, (timestamp, y))):
                    raise ValueError
            except (TypeError, ValueError) as error:
                raise ValueError(f"{path}:{reader.line_num}: invalid observation") from error
            tracks[track_id].append((timestamp, y))

    labeled = []
    for points in tracks.values():
        points.sort()
        if any(t1 <= t0 for (t0, _), (t1, _) in zip(points, points[1:])):
            raise ValueError(f"{path}: duplicate timestamps within a track")
        if points[0][1] >= hit_y:
            continue
        for index, ((t0, y0), (t1, y1)) in enumerate(zip(points, points[1:])):
            if y0 < hit_y <= y1:
                hit_time = t0 + (t1 - t0) * (hit_y - y0) / (y1 - y0)
                labeled.append([(y, hit_time - t) for t, y in points[:index + 1]])
                break
    return labeled, len(tracks)


def fit_curve(tracks, hit_y, bin_width):
    bins = defaultdict(list)
    for track in tracks:
        by_bin = defaultdict(list)
        for y, remaining in track:
            by_bin[int(y // bin_width)].append((y, remaining))
        for bin_id, samples in by_bin.items():
            # Give each note equal weight within a bin, regardless of frame rate.
            bins[bin_id].append((median(y for y, _ in samples),
                                 median(delay for _, delay in samples)))
    if len(bins) < 2:
        raise ValueError("training tracks must cover at least two vertical bins")

    heights, blocks = [], []
    for _, samples in sorted(bins.items()):
        heights.append(median(y for y, _ in samples))
        weight = len(samples)
        total = median(delay for _, delay in samples) * weight
        blocks.append((weight, total, 1))
        # Pool adjacent blocks until delay decreases toward the hit line.
        while len(blocks) > 1:
            left_weight, left_total, left_count = blocks[-2]
            right_weight, right_total, right_count = blocks[-1]
            if left_total / left_weight >= right_total / right_weight:
                break
            blocks[-2:] = [(left_weight + right_weight, left_total + right_total,
                            left_count + right_count)]

    delays = [total / weight for weight, total, count in blocks for _ in range(count)]
    return heights + [hit_y], delays + [0.0]


def interpolate(heights, delays, y):
    index = min(bisect_right(heights, y) - 1, len(heights) - 2)
    fraction = (y - heights[index]) / (heights[index + 1] - heights[index])
    return delays[index] + fraction * (delays[index + 1] - delays[index])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("train_csv", help="complete training tracks")
    parser.add_argument("validation_csv", help="complete tracks from a separate recording or song")
    parser.add_argument("output_csv", help="output lookup table with columns y,delay_ms")
    parser.add_argument("--hit-y", type=float, default=567)
    parser.add_argument("--bin-width", type=float, default=10)
    args = parser.parse_args()
    if not isfinite(args.hit_y) or not isfinite(args.bin_width) or args.bin_width <= 0:
        parser.error("hit-y must be finite and bin-width must be finite and positive")
    try:
        training, train_count = read_tracks(args.train_csv, args.hit_y)
        validation, validation_count = read_tracks(args.validation_csv, args.hit_y)
        heights, delays = fit_curve(training, args.hit_y, args.bin_width)
        observations = [(y, delay) for track in validation for y, delay in track]
        errors = [interpolate(heights, delays, y) - delay for y, delay in observations
                  if heights[0] <= y <= heights[-1]]
        if not errors:
            raise ValueError("no validation observations inside the fitted height range")
        with open(args.output_csv, "w", newline="", encoding="utf-8") as output:
            writer = csv.writer(output)
            writer.writerow(("y", "delay_ms"))
            for y in range(ceil(heights[0]), int(heights[-1] // 1) + 1):
                writer.writerow((y, round(interpolate(heights, delays, y), 3)))
    except (OSError, ValueError) as error:
        parser.error(str(error))
    absolute_errors = sorted(map(abs, errors))
    p95 = absolute_errors[ceil(0.95 * len(errors)) - 1]
    print(f"Tracks crossing line: train {len(training)}/{train_count}, "
          f"validation {len(validation)}/{validation_count}")
    print(f"Validation coverage: {len(errors)}/{len(observations)} samples "
          f"within y=[{heights[0]:.1f}, {heights[-1]:.1f}]")
    print(f"Prediction minus observed: bias {sum(errors) / len(errors):+.2f} ms, "
          f"MAE {sum(absolute_errors) / len(errors):.2f} ms, P95 {p95:.2f} ms")


if __name__ == "__main__":
    main()
