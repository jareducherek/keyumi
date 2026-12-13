"""Export a trained policy to the flat ``.kmlp`` format the C++ client reads.

Policies here are small MLPs over the observation vector, so instead of
pulling in an inference runtime the client reads the weights directly and does
the forward pass by hand. The format is deliberately boring: a header, then
dense row-major float32 matrices.

Observations are already normalized by the encoder, so no running statistics
have to travel with the weights.

Layout, all little-endian::

    magic           4 bytes   "KMLP"
    version         uint32    2 (1 was the two-player observation without jump)
    input_dim       uint32    must equal OBSERVATION_SIZE
    layer_count     uint32
    action_count    uint32    number of MultiDiscrete components
    action_sizes    uint32 * action_count
    per layer:      out_dim uint32, activation uint32 (0 tanh, 1 relu, 2 none)
    per layer:      weights float32[out_dim * in_dim] row-major, then bias float32[out_dim]
"""

from __future__ import annotations

import pathlib
import struct

import numpy as np

from keyumi._core import ACTION_SIZES, OBSERVATION_SIZE
from keyumi.policy import ActorCritic

MAGIC = b"KMLP"
VERSION = 2

# The activation codes of the C++ forward pass.
ACTIVATION_CODES = {"tanh": 0, "relu": 1, None: 2}


def export_policy(policy: ActorCritic, path: str | pathlib.Path) -> pathlib.Path:
    """Write ``policy``'s actor to ``path`` in .kmlp form and return the path."""
    layers = [
        (
            linear.weight.detach().cpu().numpy().astype(np.float32),
            linear.bias.detach().cpu().numpy().astype(np.float32),
            ACTIVATION_CODES[activation],
        )
        for linear, activation in policy.actor_layers()
    ]
    expected_logits = int(sum(ACTION_SIZES))
    if layers[-1][0].shape[0] != expected_logits:
        raise ValueError(
            f"action head emits {layers[-1][0].shape[0]} logits, expected {expected_logits} "
            f"for action sizes {list(ACTION_SIZES)}"
        )
    if layers[0][0].shape[1] != OBSERVATION_SIZE:
        raise ValueError(
            f"first layer takes {layers[0][0].shape[1]} inputs, expected {OBSERVATION_SIZE}. "
            "The observation layout changed; retrain rather than exporting."
        )

    path = pathlib.Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as handle:
        handle.write(MAGIC)
        handle.write(struct.pack("<IIII", VERSION, OBSERVATION_SIZE, len(layers), len(ACTION_SIZES)))
        for size in ACTION_SIZES:
            handle.write(struct.pack("<I", int(size)))
        for weight, _bias, activation in layers:
            handle.write(struct.pack("<II", int(weight.shape[0]), int(activation)))
        for weight, bias, _activation in layers:
            handle.write(np.ascontiguousarray(weight, dtype="<f4").tobytes())
            handle.write(np.ascontiguousarray(bias, dtype="<f4").tobytes())
    return path
