CREATE TABLE material_tags (
    material_id TEXT NOT NULL REFERENCES materials(id) ON DELETE CASCADE ON UPDATE CASCADE,
    tag TEXT NOT NULL,
    PRIMARY KEY (material_id, tag)
);

INSERT INTO material_tags (material_id, tag)
SELECT DISTINCT parent_materials_name, 'composite'
FROM materialChildren
WHERE parent_materials_name IS NOT NULL;

INSERT INTO material_tags (material_id, tag)
SELECT DISTINCT child_materials_name, 'component'
FROM materialChildren;
