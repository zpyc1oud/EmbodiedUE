"""Fast strict-fp32 PPO update with flat minibatch slicing and CUDA Graph replay."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any, cast

import torch
import torch.nn as nn
from rsl_rl.algorithms import PPO
from rsl_rl.models import MLPModel
from rsl_rl.modules.distribution import GaussianDistribution


@dataclass(slots=True)
class _CudaGraphState:
    """Static buffers and captured graph for zero-Python-overhead minibatch replay."""

    graph: torch.cuda.CUDAGraph
    key: tuple[int | bool, ...]
    s_oa: torch.Tensor
    s_oc: torch.Tensor
    s_ac: torch.Tensor
    s_va: torch.Tensor
    s_re: torch.Tensor
    s_ad: torch.Tensor
    s_olp: torch.Tensor
    s_old_params: tuple[torch.Tensor, ...]
    s_tv: torch.Tensor
    s_ts: torch.Tensor
    s_te: torch.Tensor


class FastPPO(PPO):  # type: ignore[misc]  # rsl_rl.algorithms.PPO is untyped
    """Drop-in exact fp32 replacement for upstream ``PPO.update()``."""

    optimizer: torch.optim.Optimizer
    learning_rate: float

    def __init__(self, *args: Any, optimizer: str = "adam", **kwargs: Any) -> None:
        super().__init__(*args, optimizer=optimizer, **kwargs)
        self._actor_params: list[nn.Parameter] = list(self.actor.parameters())
        self._critic_params: list[nn.Parameter] = list(self.critic.parameters())
        self._lr_tensor: torch.Tensor | None = None
        self._use_cuda_graph = False
        self._graph_state: _CudaGraphState | None = None

        if (
            torch.device(self.device).type == "cuda"
            and optimizer.lower() == "adam"
            and isinstance(self.optimizer, torch.optim.Adam)
        ):
            self._lr_tensor = torch.tensor(
                float(self.learning_rate), dtype=torch.float32, device=self.device
            )
            self.optimizer = torch.optim.Adam(
                self._actor_params + self._critic_params,
                lr=self._lr_tensor,
                fused=True,
                capturable=True,
            )
            self._use_cuda_graph = True

    def _invalidate_cuda_graph(self) -> None:
        self._graph_state = None

    def _can_use_fast_path(self) -> bool:
        if self.actor.is_recurrent or self.critic.is_recurrent:
            return False
        if self.rnd is not None or self.symmetry is not None or self.is_multi_gpu:
            return False
        if not (isinstance(self.actor, MLPModel) and isinstance(self.critic, MLPModel)):
            return False
        if type(self.actor.distribution) is not GaussianDistribution:
            return False
        if self.storage.distribution_params is None:
            return False
        batch_size = int(self.storage.num_envs * self.storage.num_transitions_per_env)
        return batch_size // int(self.num_mini_batches) > 0

    def _flatten_storage(
        self,
    ) -> tuple[
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
        torch.Tensor,
        tuple[torch.Tensor, ...],
    ]:
        st = self.storage
        assert isinstance(self.actor, MLPModel) and isinstance(self.critic, MLPModel)
        with torch.no_grad():
            obs_a = torch.cat(
                [st.observations[group].flatten(0, 1) for group in self.actor.obs_groups], dim=-1
            )
            obs_c = torch.cat(
                [st.observations[group].flatten(0, 1) for group in self.critic.obs_groups], dim=-1
            )
            obs_a = self.actor.obs_normalizer(obs_a)
            obs_c = self.critic.obs_normalizer(obs_c)
        actions = st.actions.flatten(0, 1)
        values = st.values.flatten(0, 1)
        returns = st.returns.flatten(0, 1)
        advantages = st.advantages.flatten(0, 1).reshape(-1)
        old_log_prob = st.actions_log_prob.flatten(0, 1).reshape(-1)
        assert st.distribution_params is not None
        old_dist_params = tuple(p.flatten(0, 1) for p in st.distribution_params)
        return obs_a, obs_c, actions, values, returns, advantages, old_log_prob, old_dist_params

    def _compute_and_step_minibatch(
        self,
        obs_a: torch.Tensor,
        obs_c: torch.Tensor,
        actions: torch.Tensor,
        old_values: torch.Tensor,
        returns: torch.Tensor,
        advantages: torch.Tensor,
        old_actions_log_prob: torch.Tensor,
        old_dist_params: tuple[torch.Tensor, ...],
        *,
        lr_tensor: torch.Tensor | None,
        zero_set_to_none: bool,
    ) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor]:
        assert isinstance(self.actor, MLPModel) and isinstance(self.critic, MLPModel)
        assert self.actor.distribution is not None

        if self.normalize_advantage_per_mini_batch:
            with torch.no_grad():
                advantages = (advantages - advantages.mean()) / (advantages.std() + 1e-8)

        mlp_out = self.actor.mlp(obs_a)
        self.actor.distribution.update(mlp_out)
        actions_log_prob = self.actor.get_output_log_prob(actions)
        values = self.critic.mlp(obs_c)
        distribution_params = self.actor.output_distribution_params
        entropy_mean = self.actor.output_entropy.mean()

        if self.desired_kl is not None and self.schedule == "adaptive":
            with torch.inference_mode():
                kl_mean = self.actor.get_kl_divergence(old_dist_params, distribution_params).mean()
                if lr_tensor is not None:
                    new_lr = torch.where(
                        kl_mean > self.desired_kl * 2.0,
                        (lr_tensor / 1.5).clamp(min=1e-5),
                        torch.where(
                            (kl_mean < self.desired_kl / 2.0) & (kl_mean > 0.0),
                            (lr_tensor * 1.5).clamp(max=1e-2),
                            lr_tensor,
                        ),
                    )
                    lr_tensor.copy_(new_lr)
                else:
                    if kl_mean > self.desired_kl * 2.0:
                        self.learning_rate = max(1e-5, self.learning_rate / 1.5)
                    elif kl_mean < self.desired_kl / 2.0 and kl_mean > 0.0:
                        self.learning_rate = min(1e-2, self.learning_rate * 1.5)
                    for param_group in self.optimizer.param_groups:
                        param_group["lr"] = self.learning_rate

        ratio = torch.exp(actions_log_prob - old_actions_log_prob)
        surrogate = -advantages * ratio
        surrogate_clipped = -advantages * torch.clamp(ratio, 1.0 - self.clip_param, 1.0 + self.clip_param)
        surrogate_loss = torch.maximum(surrogate, surrogate_clipped).mean()

        if self.use_clipped_value_loss:
            value_clipped = old_values + (values - old_values).clamp(-self.clip_param, self.clip_param)
            value_losses = (values - returns).square()
            value_losses_clipped = (value_clipped - returns).square()
            value_loss = torch.maximum(value_losses, value_losses_clipped).mean()
        else:
            value_loss = (returns - values).square().mean()

        loss = surrogate_loss + self.value_loss_coef * value_loss - self.entropy_coef * entropy_mean

        self.optimizer.zero_grad(set_to_none=zero_set_to_none)
        loss.backward()
        nn.utils.clip_grad_norm_(self._actor_params, self.max_grad_norm)
        nn.utils.clip_grad_norm_(self._critic_params, self.max_grad_norm)
        self.optimizer.step()

        return value_loss.detach(), surrogate_loss.detach(), entropy_mean.detach()

    def _ensure_cuda_graph(
        self,
        *,
        mini_batch_size: int,
        obs_a_dim: int,
        obs_c_dim: int,
        action_dim: int,
        dist_param_shapes: tuple[tuple[int, ...], ...],
    ) -> None:
        key: tuple[int | bool, ...] = (
            mini_batch_size,
            obs_a_dim,
            obs_c_dim,
            action_dim,
            bool(self.use_clipped_value_loss),
            bool(self.normalize_advantage_per_mini_batch),
            bool(self.desired_kl is not None and self.schedule == "adaptive"),
            *(shape[-1] for shape in dist_param_shapes),
        )
        if self._graph_state is not None and self._graph_state.key == key:
            return

        assert self._lr_tensor is not None
        device = self.device
        s_oa = torch.empty((mini_batch_size, obs_a_dim), dtype=torch.float32, device=device)
        s_oc = torch.empty((mini_batch_size, obs_c_dim), dtype=torch.float32, device=device)
        s_ac = torch.empty((mini_batch_size, action_dim), dtype=torch.float32, device=device)
        s_va = torch.empty((mini_batch_size, 1), dtype=torch.float32, device=device)
        s_re = torch.empty((mini_batch_size, 1), dtype=torch.float32, device=device)
        s_ad = torch.empty((mini_batch_size,), dtype=torch.float32, device=device)
        s_olp = torch.empty((mini_batch_size,), dtype=torch.float32, device=device)
        s_old_params = tuple(
            torch.empty((mini_batch_size, shape[-1]), dtype=torch.float32, device=device)
            for shape in dist_param_shapes
        )
        s_tv = torch.zeros((), dtype=torch.float32, device=device)
        s_ts = torch.zeros((), dtype=torch.float32, device=device)
        s_te = torch.zeros((), dtype=torch.float32, device=device)

        # Preserve initial model weights and optimizer state across warmup runs so capture is zero-drift.
        all_params = self._actor_params + self._critic_params
        saved_params = [p.detach().clone() for p in all_params]
        saved_lr = float(self.learning_rate)
        opt_state_map = cast(dict[Any, dict[str, Any]], self.optimizer.state)
        existing_opt_keys = list(opt_state_map.keys())
        saved_opt_state: dict[Any, dict[str, Any]] = {}
        for param in existing_opt_keys:
            pstate = opt_state_map[param]
            saved_opt_state[param] = {
                k: (v.clone() if isinstance(v, torch.Tensor) else v) for k, v in pstate.items()
            }

        def _mb_step() -> None:
            vl, sl, el = self._compute_and_step_minibatch(
                s_oa,
                s_oc,
                s_ac,
                s_va,
                s_re,
                s_ad,
                s_olp,
                s_old_params,
                lr_tensor=self._lr_tensor,
                zero_set_to_none=False,
            )
            s_tv.add_(vl)
            s_ts.add_(sl)
            s_te.add_(el)

        # Populate static buffers with finite dummy values for safe warmup numerics.
        with torch.no_grad():
            s_oa.zero_()
            s_oc.zero_()
            s_ac.zero_()
            s_va.zero_()
            s_re.zero_()
            s_ad.zero_()
            s_olp.zero_()
            s_old_params[0].zero_()
            for param_tensor in s_old_params[1:]:
                param_tensor.fill_(1.0)
            self._lr_tensor.fill_(saved_lr)

        set_warn = getattr(torch.autograd.graph, "set_warn_on_accumulate_grad_stream_mismatch", None)
        if callable(set_warn):
            set_warn(False)
        try:
            capture_stream = cast(Any, torch.cuda).Stream()
            capture_stream.wait_stream(torch.cuda.current_stream())
            with torch.cuda.stream(capture_stream):
                for _ in range(3):
                    _mb_step()
            torch.cuda.current_stream().wait_stream(capture_stream)

            with torch.no_grad():
                for param, saved in zip(all_params, saved_params, strict=True):
                    param.copy_(saved)
                    if param.grad is not None:
                        param.grad.zero_()
                self._lr_tensor.fill_(saved_lr)
                for param, pstate in list(opt_state_map.items()):
                    if param in saved_opt_state:
                        prev = saved_opt_state[param]
                        for k, v in prev.items():
                            if isinstance(v, torch.Tensor) and isinstance(pstate.get(k), torch.Tensor):
                                pstate[k].copy_(v)
                            else:
                                pstate[k] = v
                    else:
                        for v in pstate.values():
                            if isinstance(v, torch.Tensor):
                                v.zero_()
                s_tv.zero_()
                s_ts.zero_()
                s_te.zero_()

            graph = torch.cuda.CUDAGraph()
            with torch.cuda.graph(graph):
                _mb_step()
        finally:
            if callable(set_warn):
                set_warn(True)

        self._graph_state = _CudaGraphState(
            graph=graph,
            key=key,
            s_oa=s_oa,
            s_oc=s_oc,
            s_ac=s_ac,
            s_va=s_va,
            s_re=s_re,
            s_ad=s_ad,
            s_olp=s_olp,
            s_old_params=s_old_params,
            s_tv=s_tv,
            s_ts=s_ts,
            s_te=s_te,
        )

    def update(self) -> dict[str, float]:
        """Run exact fp32 PPO epochs over stored rollouts."""

        if not self._can_use_fast_path():
            return cast(dict[str, float], super().update())

        batch_size = int(self.storage.num_envs * self.storage.num_transitions_per_env)
        num_mini_batches = int(self.num_mini_batches)
        mini_batch_size = batch_size // num_mini_batches
        indices = torch.randperm(
            num_mini_batches * mini_batch_size, requires_grad=False, device=self.device
        )

        obs_a, obs_c, actions, values, returns, advantages, old_log_prob, old_dist_params = (
            self._flatten_storage()
        )
        oa_p = obs_a[indices]
        oc_p = obs_c[indices]
        ac_p = actions[indices]
        va_p = values[indices]
        re_p = returns[indices]
        ad_p = advantages[indices]
        olp_p = old_log_prob[indices]
        old_p = tuple(p[indices] for p in old_dist_params)

        num_epochs = int(self.num_learning_epochs)
        num_updates = num_epochs * num_mini_batches

        if self._use_cuda_graph and getattr(self, "debug_recorder", None) is None:
            self._ensure_cuda_graph(
                mini_batch_size=mini_batch_size,
                obs_a_dim=int(obs_a.shape[-1]),
                obs_c_dim=int(obs_c.shape[-1]),
                action_dim=int(actions.shape[-1]),
                dist_param_shapes=tuple(p.shape for p in old_dist_params),
            )
            gs = self._graph_state
            assert gs is not None and self._lr_tensor is not None
            with torch.no_grad():
                self._lr_tensor.fill_(float(self.learning_rate))
                gs.s_tv.zero_()
                gs.s_ts.zero_()
                gs.s_te.zero_()

            for _ in range(num_epochs):
                for batch_idx in range(num_mini_batches):
                    start = batch_idx * mini_batch_size
                    stop = start + mini_batch_size
                    gs.s_oa.copy_(oa_p[start:stop])
                    gs.s_oc.copy_(oc_p[start:stop])
                    gs.s_ac.copy_(ac_p[start:stop])
                    gs.s_va.copy_(va_p[start:stop])
                    gs.s_re.copy_(re_p[start:stop])
                    gs.s_ad.copy_(ad_p[start:stop])
                    gs.s_olp.copy_(olp_p[start:stop])
                    for dst_param, src_param in zip(gs.s_old_params, old_p, strict=True):
                        dst_param.copy_(src_param[start:stop])
                    gs.graph.replay()

            self.learning_rate = float(self._lr_tensor.item())
            mean_value_loss = float(gs.s_tv.item()) / num_updates
            mean_surrogate_loss = float(gs.s_ts.item()) / num_updates
            mean_entropy = float(gs.s_te.item()) / num_updates
            self.storage.clear()
            return {
                "value": mean_value_loss,
                "surrogate": mean_surrogate_loss,
                "entropy": mean_entropy,
            }

        total_v = torch.zeros((), dtype=torch.float32, device=self.device)
        total_s = torch.zeros((), dtype=torch.float32, device=self.device)
        total_e = torch.zeros((), dtype=torch.float32, device=self.device)
        for _ in range(num_epochs):
            for batch_idx in range(num_mini_batches):
                start = batch_idx * mini_batch_size
                stop = start + mini_batch_size
                vl, sl, el = self._compute_and_step_minibatch(
                    oa_p[start:stop],
                    oc_p[start:stop],
                    ac_p[start:stop],
                    va_p[start:stop],
                    re_p[start:stop],
                    ad_p[start:stop],
                    olp_p[start:stop],
                    tuple(p[start:stop] for p in old_p),
                    lr_tensor=self._lr_tensor,
                    zero_set_to_none=True,
                )
                total_v.add_(vl)
                total_s.add_(sl)
                total_e.add_(el)
        if self._lr_tensor is not None:
            self.learning_rate = float(self._lr_tensor.item())

        self.storage.clear()
        return {
            "value": float(total_v.item()) / num_updates,
            "surrogate": float(total_s.item()) / num_updates,
            "entropy": float(total_e.item()) / num_updates,
        }

    def save(self) -> dict[str, Any]:
        """Serialize models and optimizer state with portable float learning rate."""

        saved = cast(dict[str, Any], super().save())
        opt_state = saved.get("optimizer_state_dict")
        if isinstance(opt_state, dict) and "param_groups" in opt_state:
            opt_copy = dict(opt_state)
            opt_copy["param_groups"] = [
                {
                    **group,
                    "lr": float(group["lr"].item() if isinstance(group["lr"], torch.Tensor) else group["lr"]),
                }
                for group in opt_state["param_groups"]
            ]
            saved["optimizer_state_dict"] = opt_copy
        return saved

    def load(self, loaded_dict: dict[str, Any], load_cfg: dict[str, Any] | None, strict: bool) -> bool:
        """Restore checkpoint state and rebind capturable LR / device optimizer step tensors."""

        result = bool(super().load(loaded_dict, load_cfg, strict))
        raw_lr = self.optimizer.param_groups[0]["lr"]
        self.learning_rate = float(raw_lr.item() if isinstance(raw_lr, torch.Tensor) else raw_lr)
        if self._lr_tensor is not None:
            self._lr_tensor.fill_(self.learning_rate)
            for group in self.optimizer.param_groups:
                group["lr"] = self._lr_tensor
                if "capturable" in group:
                    group["capturable"] = True
                if "fused" in group:
                    group["fused"] = True
            for pstate in self.optimizer.state.values():
                step = pstate.get("step")
                if isinstance(step, torch.Tensor) and step.device != self._lr_tensor.device:
                    pstate["step"] = step.to(device=self._lr_tensor.device)
            self._invalidate_cuda_graph()
        return result


__all__ = ["FastPPO"]
