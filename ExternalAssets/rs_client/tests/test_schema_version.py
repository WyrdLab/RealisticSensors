"""rs_client ships the server's schema and refuses a server built for another one (testbed 2.1d B4,
RS ADR-0044).

The copy at rs_client/schema/rs_api.schema.json is package data: an installed rs_client carries the
contract it was written against. It must be the plugin's Schema/rs_api.schema.json byte for byte, and
RsClient.connect asks the server's `describe` for its schema_version and raises RsSchemaMismatch when it
is not the copy's `version`. The server here is the conftest's stub HTTP server.
"""
from __future__ import annotations

import importlib.resources
import json
import pathlib

import pytest

from rs_client import RsApiError, RsClient, RsError, RsSchemaMismatch, RsTransportError

_HERE = pathlib.Path(__file__).resolve()
_SCHEMA = _HERE.parents[3] / "Schema" / "rs_api.schema.json"        # the plugin's, which the server loads
_COPY = _HERE.parents[1] / "rs_client" / "schema" / "rs_api.schema.json"


def _copy_version() -> str:
    return json.loads(_COPY.read_text(encoding="utf-8"))["version"]


def test_the_shipped_copy_is_the_plugin_schema_byte_for_byte():
    assert _COPY.read_bytes() == _SCHEMA.read_bytes(), (
        f"{_COPY} differs from {_SCHEMA}: copy the plugin's schema over it (cp, never an edit by hand) "
        "in the commit that changes the schema")


def test_the_copy_is_package_data():
    # What an installed rs_client reads: the resource inside the package, not a path into the plugin.
    shipped = importlib.resources.files("rs_client").joinpath("schema", "rs_api.schema.json")
    assert shipped.read_bytes() == _SCHEMA.read_bytes()


def test_connect_reads_the_servers_schema_version(stub_server):
    stub_server.result = {"actors": []}
    rs = RsClient.connect(stub_server.endpoint, timeout_s=5)
    assert stub_server.last_request["method"] == "describe"
    assert rs.find_actors() == []                      # and the client is usable


def test_connect_refuses_a_server_built_for_another_schema(stub_server):
    stub_server.describe = dict(stub_server.describe, schema_version="1999-01-01.1")
    with pytest.raises(RsSchemaMismatch) as ei:
        RsClient.connect(stub_server.endpoint, timeout_s=5)
    err = ei.value
    assert isinstance(err, RsError) and not isinstance(err, RsApiError)
    # Not a transport failure either: the server answered, with another schema. A caller retrying on
    # RsTransportError (a world swap drops the connection) must not retry this.
    assert not isinstance(err, RsTransportError)
    assert (err.server_version, err.client_version) == ("1999-01-01.1", _copy_version())
    assert "1999-01-01.1" in str(err) and _copy_version() in str(err), str(err)


def test_connect_refuses_a_describe_without_a_schema_version(stub_server):
    stub_server.describe = {"methods": []}
    with pytest.raises(RsSchemaMismatch) as ei:
        RsClient.connect(stub_server.endpoint, timeout_s=5)
    assert ei.value.server_version is None
    assert _copy_version() in str(ei.value)
