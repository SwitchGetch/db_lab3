CREATE INDEX idx_material_tags_tag ON material_tags(tag);

CREATE VIEW active_materials AS
SELECT m.id, m.description, m.symmetries_name, s.user_name AS symmetry_label
FROM materials AS m
LEFT JOIN symmetries AS s ON s.name = m.symmetries_name
WHERE m.is_active = 1;
