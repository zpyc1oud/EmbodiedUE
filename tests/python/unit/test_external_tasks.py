from importlib.metadata import EntryPoint, EntryPoints

import pytest

from kinegen.tasks.registry import create_default_registry


def test_only_enabled_entry_point_is_loaded(monkeypatch: pytest.MonkeyPatch) -> None:
    builtins = create_default_registry(external_tasks=()).list()
    points = EntryPoints(
        [
            EntryPoint(
                name="cartpole",
                value="kinegen.tasks.cartpole.registration:create_cartpole_registration",
                group="kinegen.tasks",
            ),
            EntryPoint(name="unused", value="missing_package:factory", group="kinegen.tasks"),
        ]
    )
    monkeypatch.setattr("importlib.metadata.entry_points", lambda **kwargs: points)
    assert create_default_registry(external_tasks=()).list() == builtins
    from kinegen.errors import RegistryError

    with pytest.raises(RegistryError, match=r"cartpole.*already registered") as error:
        create_default_registry(external_tasks=("cartpole",))
    assert error.value.code == "DUPLICATE_TASK_ID"


@pytest.mark.parametrize(
    ("value", "code", "message"),
    [
        ("kinegen.tasks.cartpole.config:CARTPOLE_TASK_ID", "INVALID_FACTORY", "callable"),
        ("builtins:dict", "INVALID_REGISTRATION", "TaskRegistration"),
        ("missing_package:factory", "EXTERNAL_TASK_LOAD_FAILED", "missing_package"),
        ("builtins:len", "EXTERNAL_TASK_LOAD_FAILED", "zero-argument"),
    ],
)
def test_invalid_declarations_explain_the_source(
    monkeypatch: pytest.MonkeyPatch,
    value: str,
    code: str,
    message: str,
) -> None:
    from kinegen.errors import RegistryError

    points = EntryPoints([EntryPoint(name="broken", value=value, group="kinegen.tasks")])
    monkeypatch.setattr("importlib.metadata.entry_points", lambda **kwargs: points)
    with pytest.raises(RegistryError, match=message) as error:
        create_default_registry(external_tasks=("broken",))
    assert error.value.code == code
    assert "broken" in str(error.value)
    assert value in str(error.value)


def test_missing_and_ambiguous_names_fail_before_import(monkeypatch: pytest.MonkeyPatch) -> None:
    from kinegen.errors import RegistryError

    point = EntryPoint(name="ambiguous", value="missing:factory", group="kinegen.tasks")
    monkeypatch.setattr("importlib.metadata.entry_points", lambda **kwargs: EntryPoints([point, point]))
    with pytest.raises(RegistryError) as error:
        create_default_registry(external_tasks=("missing",))
    assert error.value.code == "EXTERNAL_TASK_NOT_FOUND"
    with pytest.raises(RegistryError) as error:
        create_default_registry(external_tasks=("ambiguous",))
    assert error.value.code == "DUPLICATE_ENTRY_POINT"


def test_cli_reports_duplicate_without_recursive_suggestions(
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    from kinegen.cli.main import main

    builtins = create_default_registry(external_tasks=()).list()
    point = EntryPoint(
        name="duplicate",
        value="kinegen.tasks.cartpole.registration:create_cartpole_registration",
        group="kinegen.tasks",
    )
    monkeypatch.setattr("importlib.metadata.entry_points", lambda **kwargs: EntryPoints([point]))
    monkeypatch.setenv("KINEGEN_TASK_PLUGINS", " duplicate ")
    assert main(["tasks"]) == 1
    assert "already registered" in capsys.readouterr().out
    assert create_default_registry(external_tasks=()).list() == builtins
