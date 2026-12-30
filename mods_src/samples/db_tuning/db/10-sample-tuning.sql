-- Clean-room SQL tuning template for ForzaTech SQLite databases.
-- Placeholders like {{price_scale}} are substituted from the [[option]] values
-- in mod.toml before applying against the private modded gamedb.slt copy.
UPDATE Data_Car
SET BaseCost = CAST(ROUND(BaseCost * {{price_scale}}) AS INT)
WHERE BaseCost > 0;
