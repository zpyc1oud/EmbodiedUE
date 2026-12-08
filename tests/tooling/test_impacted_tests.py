"""Tests for scripts/select_impacted_tests.py change-impact tiering."""

from __future__ import annotations

from scripts.select_impacted_tests import main, plan_impacted_tests


def test_codec_edit_selects_l0_protocol_without_ue_build() -> None:
    plan = plan_impacted_tests(["src/uerl/core/codec/session.py"])
    assert plan.tier == "L0-instant"
    assert plan.requires_ue_build is False
    assert "tests/protocol" in plan.pytest_targets
    assert "UERL.Unit.Transport" in plan.ue_automation_filters


def test_cpp_policy_edit_selects_l2_targeted_ue_policy_filter() -> None:
    plan = plan_impacted_tests(["engine/Plugins/UERLEngine/Source/UERLPolicy/Private/UERLPolicyController.cpp"])
    assert plan.tier == "L2-targeted-ue"
    assert plan.requires_ue_build is True
    assert plan.ue_automation_filters == ("UERL.Unit.Policy",)
    assert "tests/tooling/test_arch_boundaries.py" in plan.pytest_targets


def test_docs_only_edit_skips_pytest_and_ue() -> None:
    plan = plan_impacted_tests(["README.md"])
    assert plan.tier == "L0-docs-only"
    assert plan.run_docs_check is True
    assert plan.requires_ue_build is False
    assert plan.pytest_targets == ()


def test_cli_json_output_exits_zero() -> None:
    assert main(["--files", "scripts/dev.py", "--json"]) == 0
