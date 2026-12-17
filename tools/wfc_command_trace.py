"""Decode WFC command delivery windows to CSV. Times are microseconds from the first CPU clock sample."""
import argparse
import csv
from pathlib import Path
import struct
import sys

HEADER = struct.Struct("<8s3Q")
EVENT = struct.Struct("<5Q")
PUBLISH, TAKE, DONE, SUBMIT, FLUSHED, GPU, CLOCK, FRAME, EARLY, PRE_HDR, HDR_LEAD = range(1, 12)


def windows(data):
    pos = 0
    while pos < len(data):
        if len(data) - pos < HEADER.size:
            print("Incomplete trailing trace header", file=sys.stderr)
            return
        magic, frame, count, dropped = HEADER.unpack_from(data, pos)
        pos += HEADER.size
        if magic != b"WFCFEED1" or count > 16384:
            raise ValueError(f"Bad trace header at {pos - HEADER.size}")
        end = pos + count * EVENT.size
        if end > len(data):
            print(f"Incomplete trailing window at frame {frame}", file=sys.stderr)
            return
        if dropped:
            print(f"Skipping frame {frame}: {dropped} lost events", file=sys.stderr)
        else:
            yield frame, list(EVENT.iter_unpack(data[pos:end]))
        pos = end


def jobs(frame, events):
    clocks = [(b, (a+c)//2, (c-a+1)//2) for kind, _, a, b, c in events if kind == CLOCK]
    if len(clocks) != 2 or clocks[1][0] <= clocks[0][0] or clocks[1][1] <= clocks[0][1]:
        raise ValueError(f"Invalid clock anchors at frame {frame}")
    (g0, c0, err0), (g1, c1, err1) = clocks

    def aligned(tick):
        return c0 + (tick - g0) * (c1 - c0) // (g1 - g0)

    publications, submissions, flushes, spans = {}, {}, {}, {}
    batch = (None, None)
    other_submits = []
    worker_intervals = []
    early = {}
    pre_hdr = {}
    hdr_lead = {}
    for kind, t, a, b, c in events:
        if kind == PUBLISH:
            publications[a] = t
        elif kind == TAKE:
            published = publications.pop(b, None)
            if published is not None:
                publications = {key: when for key, when in publications.items() if when > published}
            batch = published, t
        elif kind == DONE:
            if batch[1] is not None:
                worker_intervals.append((batch[1], t))
            batch = None, None
        elif kind == EARLY:
            early[a] = c
        elif kind == PRE_HDR:
            pre_hdr[a] = c
        elif kind == HDR_LEAD:
            hdr_lead[a] = c
        elif kind == SUBMIT:
            if a:
                submissions[a] = (*batch, t)
            else:
                other_submits.append(t)
        elif kind == FLUSHED and a:
            flushes[a] = t
        elif kind == GPU and g0 <= b <= c <= g1:
            spans[a] = aligned(b), aligned(c)
    for work, (start, end) in sorted(spans.items()):
        if work not in submissions or work not in flushes:
            continue
        published, taken, submit = submissions[work]
        prior_end = spans.get(work-1, (None, None))[1]

        def us(t):
            return "" if t is None else round((t-c0)/1000, 2)

        gap = "" if prior_end is None else round((start-prior_end)/1000, 2)
        others = "" if prior_end is None else sum(prior_end <= t <= start for t in other_submits)
        before_submit = inside_batch = ""
        if prior_end is not None:
            limit = min(start, submit)
            before_submit = round(max(0, limit - prior_end) / 1000, 2)
            inside_batch = round(sum(max(0, min(stop, limit) - max(begin, prior_end))
                                     for begin, stop in worker_intervals) / 1000, 2)
        yield (frame, work, us(published), us(taken), us(submit), us(flushes[work]),
               us(prior_end), us(start), us(end), gap, others, round(max(err0,err1)/1000, 2),
               before_submit, inside_batch, early.get(work, ""), pre_hdr.get(work, ""), hdr_lead.get(work, ""))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("window_frame","work","ring_publish_us","batch_take_us","submit_us","flush_return_us",
                     "prev_gpu_end_us","gpu_start_us","gpu_end_us","gpu_gap_us","other_submits_in_gap",
                     "clock_bracket_half_us","gap_before_submit_us","batch_wall_in_gap_before_submit_us","early_after_draws",
                     "pre_hdr_after_draws","hdr_lead_after_color_draws"))
    for frame, events in windows(args.trace.read_bytes()):
        writer.writerows(jobs(frame, events))


if __name__ == "__main__":
    main()
