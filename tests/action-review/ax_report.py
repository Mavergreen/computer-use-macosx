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


def validate_run(data):
    metrics = {"off_us", "on_us", "off_bytes", "on_bytes"}
    if (not isinstance(data, dict) or set(data) != {"width", "height", "pairs", "trusted"}
            or data["trusted"] is not False
            or any(type(data[k]) is not int or data[k] <= 0 for k in ("width", "height"))
            or not isinstance(data["pairs"], list) or len(data["pairs"]) != 10):
        raise ValueError("unexpected no-AX report")
    for pair in data["pairs"]:
        if (not isinstance(pair, dict) or set(pair) != metrics | {"identical"}
                or type(pair["identical"]) is not bool
                or any(type(pair[k]) is not int or pair[k] <= 0 for k in metrics)):
            raise ValueError("unexpected pair")
    return data


if __name__ == "__main__":
    validator = validate_run if sys.argv[1:] == ["--no-ax"] else validate
    print(json.dumps(validator(json.load(sys.stdin)), sort_keys=True))
