"""Allow only aggregate server diagnostics into the public CI artifact."""
import json
import sys


def validate(data):
    flags = {"trusted", "locked"}
    counts = {"display_count", "width_points", "height_points",
              "width_pixels", "height_pixels"}
    if (not isinstance(data, dict) or set(data) != flags | counts
            or any(type(data[k]) is not bool for k in flags)
            or any(type(data[k]) is not int or data[k] <= 0 for k in counts)):
        raise ValueError("unexpected diagnostic schema")
    return data


if __name__ == "__main__":
    print(json.dumps(validate(json.load(sys.stdin)), sort_keys=True))
