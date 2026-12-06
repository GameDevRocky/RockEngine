from collections.abc import Iterable

from rock_engine.components import collider_module
from ...utils.re_math import Vector2
from .component_handler import Component

class Collider(Component):
    _type_name = "BoxCollider"
    __slots__ = ()

    def __init__(self, obj_id=None):
        super().__init__(obj_id)

    def _collider_key(self):
        return self._resolve_component_id() or self._gameobject_id

    @property
    def collision_layer(self) -> str:
        """The stable ID of this collider's layer."""
        return collider_module.get_collision_layer(self._resolve_component_id() or "")

    @collision_layer.setter
    def collision_layer(self, value: str):
        collider_module.set_collision_layer(self._resolve_component_id() or "", value)

    @property
    def include_layers(self) -> list[str]:
        """Layer IDs this collider explicitly allows."""
        return collider_module.get_include_layers(self._resolve_component_id() or "")

    @include_layers.setter
    def include_layers(self, value: Iterable[str]):
        if isinstance(value, str):
            raise TypeError("include_layers expects a collection of layer IDs")
        collider_module.set_include_layers(self._resolve_component_id() or "", list(value))

    @property
    def exclude_layers(self) -> list[str]:
        """Layer IDs this collider explicitly blocks."""
        return collider_module.get_exclude_layers(self._resolve_component_id() or "")

    @exclude_layers.setter
    def exclude_layers(self, value: Iterable[str]):
        if isinstance(value, str):
            raise TypeError("exclude_layers expects a collection of layer IDs")
        collider_module.set_exclude_layers(self._resolve_component_id() or "", list(value))

    @property
    def layer_override_priority(self) -> int:
        """Higher priority wins conflicting overrides; exclusions win ties."""
        return collider_module.get_layer_override_priority(self._resolve_component_id() or "")

    @layer_override_priority.setter
    def layer_override_priority(self, value: int):
        collider_module.set_layer_override_priority(self._resolve_component_id() or "", value)

    @property
    def collision_layers(self) -> dict[str, str]:
        """Available layer IDs mapped to their display names."""
        return collider_module.get_collision_layers(self._resolve_component_id() or "")

    @property
    def center(self) -> Vector2:
        return Vector2._bound(collider_module.get_center, collider_module.set_center, self._collider_key())

    @center.setter
    def center(self, value: Vector2):
        collider_module.set_center(self._collider_key(), value.x, value.y)

    @property
    def density(self) -> float:
        return collider_module.get_density(self._collider_key())

    @density.setter
    def density(self, value: float):
        collider_module.set_density(self._collider_key(), float(value))

    @property
    def bounciness(self) -> float:
        return collider_module.get_bounciness(self._collider_key())

    @bounciness.setter
    def bounciness(self, value: float):
        collider_module.set_bounciness(self._collider_key(), float(value))

    @property
    def friction(self) -> float:
        return collider_module.get_friction(self._collider_key())

    @friction.setter
    def friction(self, value: float):
        collider_module.set_friction(self._collider_key(), float(value))

    @property
    def rolling_resistance(self) -> float:
        return collider_module.get_rolling_resistance(self._collider_key())

    @rolling_resistance.setter
    def rolling_resistance(self, value: float):
        collider_module.set_rolling_resistance(self._collider_key(), float(value))

    @property
    def is_sensor(self) -> bool:
        return collider_module.get_is_sensor(self._collider_key())

    @is_sensor.setter
    def is_sensor(self, value: bool):
        collider_module.set_is_sensor(self._collider_key(), bool(value))
