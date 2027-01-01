"""permissions.py: the special cases of who owns what in the root filesystem."""
import os

LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "permissions.txt")


def read():
    """Returns {path: (mode, user, group)}."""
    found = {}
    with open(LIST) as f:
        for line in f:
            words = line.split("#")[0].split()
            if words:
                path, mode, user, group = words
                found[path] = (int(mode, 8), int(user), int(group))
    return found
